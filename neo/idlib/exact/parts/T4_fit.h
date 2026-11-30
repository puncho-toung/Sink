// ExactTerrain part T4 -- exact integer region fitting (M2.5).
#ifndef EXACT_PART_T4_FIT_H
#define EXACT_PART_T4_FIT_H

#include <cstdint>
#include <cstddef>
#include "T0_decls.h"
#include "C1_arith.h"
#include "C2_triple.h"

namespace exact { namespace terrain {

namespace detail {
// From the shelved T6 (M2.9), verbatim: the fitter's displaced-point admission rule.
// The lattice terms gi*I + gj*J and z0 are integers. Reduce before multiplying:
// each product has magnitude < 2^62, and the sum of its residues is < 2^32.
constexpr bool FitAdmits( int64_t gi, int64_t gj, int32_t dx, int32_t dy, int32_t step ) {
    if ( step <= 0 ) { return false; }
    const int64_t s = step;
    const int64_t rx = ( ( gi % s ) * ( int64_t( dx ) % s ) ) % s;
    const int64_t ry = ( ( gj % s ) * ( int64_t( dy ) % s ) ) % s;
    return ( rx + ry ) % s == 0;
}
} // namespace detail

// Derivation and assumptions (P1--P11).
// Input/output arrays have their declared lengths and do not overlap each other
// or the input records. Only referenced region samples are points; a Tile need
// not otherwise be valid. Invalid pointers cannot be dereferenced or restored.
// Origins need not be checked here: the map-frame lattice, rather than a local
// clamped vertex number, defines rounding. Half-step offsets are rejected.
// A coordinate outside int32 in origin+sample has its diagnostic a saturated to
// int32: Diag cannot represent that invalid coordinate. Other range a's are exact.
//
// Write I=floor((x+s/2)/s), dx=x-sI (and J,dy). Admission is precisely
// s | gi*dx+gj*dy. On-lattice pairs sharing a row imply
//   ceil((dz-2*tau)/dI) <= gi <= floor((dz+2*tau)/dI),
// and columns similarly. Intersecting EVERY pair makes the box necessary and
// independent of order. Missing axes or more than 2^20 gradient pairs are bad
// input. An empty axis has no feasible gradient. The origin is (s*min I,s*min J).
//
// For one gradient put P=(gi*(x-X0)+gj*(y-Y0))/s and r=z-P at each joined point.
// Intersect [r-tau,r+tau], singleton {r} for fixed points, and the output-height
// bounds shifted by -P. On that interval max|z0-r| = max(z0-rmin,rmax-z0),
// so its minimum is at the clamped floor/ceil midpoint. Compare their sums and
// z0 to finish the tie. If a key is rejected, merging the decreasing and
// increasing z0 sequences around that midpoint visits EVERY remaining integer
// in (max move,sum move,z0) order. The first acceptable key is best for that
// gradient; comparison across gradients implements (L,max,sum,gi,gj,z0).
//
// For failure diagnostics let l=max(r-a), u=min(r+a), a=0 fixed, tau otherwise.
// Emax(z)=max(0,l-z,z-u); its minimum e=max(0,ceil((l-u)/2)) has integer interval
// [l-e,u+e]. Esum is the convex sum of distances to [r-a,r+a]. Its discrete
// derivative is the number of upper endpoints <=z minus lower endpoints >z.
// Two binary searches find its entire minimizer interval, then the midpoint
// rule minimizes max move, followed by sum move and z0. This proves P7 without
// a scratch array, a sampled z0 search, or a floating-point predicate.
//
// Arithmetic: validated |x|,|y|<=132096, |z|<=262143, 64<=s<=256,
// 0<=tau<=INT32_MAX. Pair numerators have magnitude <2^33, denominators <=4128;
// cross products and rational-midpoint numerators <2^48. A nonempty accepted
// axis has width <=2^20 and meets [-524286,524286], hence |g|<2^21. An empty
// axis's diagnostic midpoint is within that latter interval; emptiness implies
// tau<262143, so its other axis has width <2^20 and |g|<2^20. Thus |P|<2^35,
// |r|<2^36, and all interval, midpoint, slope-count, move and key arithmetic
// fits int64 (a loose bound on diagnostic moves is 2^39). Feasible sums are
// uint64 and <=n*tau<2^63. Diagnostic sums, unconstrained by tau, use I128
// (<2^71 for n<=2^32-1); they must not silently wrap a uint64 accumulator.
// Products of search widths are compared by division before multiplying.
//
// R-S.3 reachability: each axis has an on-lattice pair, which always joins.
// Any height-budget-feasible plane therefore has |gi|,|gj|<=524286, so its
// primitive normal norm is <2^20. A Gauss-reduced basis has angle sine >=sqrt(3)/2
// and shortest length >=1, hence both lengths <=2|n|/sqrt(3)<2^21. The foot has
// norm no larger than a joined point's norm (<2^19). Rounding its two basis
// coordinates and adding a basis vector bounds every triple point's norm by
// |foot|+1.5*(|u|+|v|)<2^23<2^24. Actual triple rejection is thus unreachable
// for feasible valid inputs here, but CanonicalTriple is still required and
// checked. EXACT_TEST_FIT_ACCEPT_KEY(key), when defined, may additionally reject
// keys to exercise the complete fallback path; it never bypasses that check.
//
// Idempotence is a GUARANTEE when the first fit has L=0 and tau<=255, not an
// unconditional per-instance iff. On its output the chosen plane has cost
// (0,0,0,...); a zero-move competitor agrees at every point, was feasible in
// the original box, and would already have won the original ties. New pair
// intervals are centered on the gradient and each axis has at most 4*tau+1
// integers, giving <=1021^2<2^20 candidates. For tau=300 this size guarantee
// fails; with points left out, a later fit may admit more points and change key.
// Changing X0,Y0 adds one gradient-dependent constant to every residual and
// feasible z0; it changes neither moves nor per-gradient z0 ordering.

namespace detail {

inline int64_t FitFloor( int64_t n, int64_t d ) { return n / d - ( n % d < 0 ? 1 : 0 ); }
inline int64_t FitCeil( int64_t n, int64_t d ) { return -FitFloor( -n, d ); }
inline int64_t FitAbs( int64_t x ) { return x < 0 ? -x : x; }
inline int64_t FitMin( int64_t a, int64_t b ) { return a < b ? a : b; }
inline int64_t FitMax( int64_t a, int64_t b ) { return a > b ? a : b; }
inline int64_t FitClamp( int64_t x, int64_t lo, int64_t hi ) { return x < lo ? lo : ( x > hi ? hi : x ); }
inline int32_t FitDiagInt( int64_t x ) {
    return x < INT32_MIN ? INT32_MIN : ( x > INT32_MAX ? INT32_MAX : static_cast<int32_t>( x ) );
}
inline void FitClearDiags( Diag* d, uint32_t maxD ) {
    if ( d ) { for ( uint32_t i = 0; i < maxD; ++i ) { d[i] = Diag{}; } }
}
struct FitNode { int64_t x, y, z; uint8_t fixed, displaced; };
struct FitLattice { int64_t i, j; int32_t dx, dy; };
inline FitLattice FitLocate( const FitNode& p, int32_t s ) {
    const int64_t i = FitFloor( p.x + s / 2, s ), j = FitFloor( p.y + s / 2, s );
    return { i, j, static_cast<int32_t>( p.x - i * s ), static_cast<int32_t>( p.y - j * s ) };
}
inline bool FitOnLattice( const FitLattice& p ) { return p.dx == 0 && p.dy == 0; }

struct FitPointSource {
    const FitPoint* pts; uint32_t first, end;
    inline bool active( uint32_t ) const { return true; }
    inline FitNode get( uint32_t k ) const {
        const FitPoint& p = pts[k]; return { p.x, p.y, p.z, p.fixed, p.displaced };
    }
    inline int64_t lowZ() const { return -262143; }
    inline int64_t highZ() const { return 262143; }
    inline Diag diag( uint32_t code, uint32_t k, int64_t a, int64_t b ) const {
        return { code, 0, 0, k, 0, FitDiagInt( a ), FitDiagInt( b ) };
    }
};
struct FitRegionSource {
    const Tile* tile; const int16_t* member; uint32_t first, end;
    inline bool active( uint32_t k ) const { return member[k] != 0; }
    inline FitNode get( uint32_t k ) const {
        const Sample& p = tile->samples[k];
        const int64_t x = int64_t( tile->origin[0] ) + p.x;
        const int64_t y = int64_t( tile->origin[1] ) + p.y;
        const int64_t z = int64_t( tile->origin[2] ) + p.z;
        // A0.6 (director's reconciliation 2026-11-06): only SAMPLE_PINNED pins; |x|, |y| or |z| = 4096 was a cell leftover.
        const bool fixed = ( p.flags & SAMPLE_PINNED ) != 0;
        // s is validated before this source is used; coordinates are int64.
        const int64_t s = tile->step;
        const bool displaced = x % s != 0 || y % s != 0;
        return { x, y, z, static_cast<uint8_t>( fixed ), static_cast<uint8_t>( displaced ) };
    }
    inline int64_t lowZ() const { return FitMax( -262143, int64_t( tile->origin[2] ) - 32768 ); }
    inline int64_t highZ() const { return FitMin( 262143, int64_t( tile->origin[2] ) + 32767 ); }
    inline Diag diag( uint32_t code, uint32_t k, int64_t a, int64_t b ) const {
        const bool point = k != UINT32_MAX;
        return { code, tile->tileId, 0, point ? tile->samples[k].id : 0,
                 point ? tile->samples[k].generation : 0, FitDiagInt( a ), FitDiagInt( b ) };
    }
};
struct FitAxis {
    bool set; int64_t ln, ld, hn, hd, lo, hi;
};
// F8 (wave 2): FitBound with the pair's own half-width sum; FitBound is the width 2 tau.
inline void FitBoundWidth( FitAxis* a, int64_t dz, int64_t delta, int64_t width ) {
    if ( delta < 0 ) { delta = -delta; dz = -dz; }
    const int64_t ln = dz - width, hn = dz + width;
    if ( !a->set || ln * a->ld > a->ln * delta ) { a->ln = ln; a->ld = delta; }
    if ( !a->set || hn * a->hd < a->hn * delta ) { a->hn = hn; a->hd = delta; }
    a->set = true;
    a->lo = FitCeil( a->ln, a->ld ); a->hi = FitFloor( a->hn, a->hd );
}
inline void FitBound( FitAxis* a, int64_t dz, int64_t delta, int64_t tau ) { FitBoundWidth( a, dz, delta, 2 * tau ); }
inline int64_t FitEmptyAxis( const FitAxis& a ) {
    return FitFloor( a.ln * a.hd + a.hn * a.ld + a.ld * a.hd, 2 * a.ld * a.hd );
}
struct FitGradient {
    uint32_t left; int64_t lo, hi, rmin, rmax, el, eu;
};
struct FitScore {
    bool valid; uint32_t left; int64_t emax, mmax; I128 esum, msum;
    int64_t gi, gj, z0; Plane key;
};
inline bool FitScoreLess( const FitScore& a, const FitScore& b, bool diagnosis ) {
    if ( !b.valid ) { return true; }
    if ( a.left != b.left ) { return a.left < b.left; }
    if ( diagnosis ) {
        if ( a.emax != b.emax ) { return a.emax < b.emax; }
        const int c = exact::Cmp( a.esum, b.esum ); if ( c ) { return c < 0; }
    }
    if ( a.mmax != b.mmax ) { return a.mmax < b.mmax; }
    const int c = exact::Cmp( a.msum, b.msum ); if ( c ) { return c < 0; }
    if ( a.gi != b.gi ) { return a.gi < b.gi; }
    if ( a.gj != b.gj ) { return a.gj < b.gj; }
    return a.z0 < b.z0;
}
// Called only on points FitSearch's displacement pass accepted, where a point that is not displaced has dx = dy = 0, which
// FitAdmits always admits (F8, wave 2: that case skips FitLocate and FitAdmits; same offset and residual).
inline bool FitResidual( const FitNode& p, int32_t s, int64_t x0, int64_t y0,
                         int64_t gi, int64_t gj, int64_t* r, int64_t* offset ) {
    if ( !p.displaced ) {
        *offset = ( gi * ( p.x - x0 ) + gj * ( p.y - y0 ) ) / s;
        *r = p.z - *offset;
        return true;
    }
    const FitLattice lattice = FitLocate( p, s );
    if ( !FitAdmits( gi, gj, lattice.dx, lattice.dy, s ) ) { return false; }
    *offset = ( gi * ( p.x - x0 ) + gj * ( p.y - y0 ) ) / s;
    *r = p.z - *offset;
    return true;
}
template<class Source>
inline FitGradient FitGradientInfo( const Source& source, int32_t s, int64_t tau,
                                    int64_t x0, int64_t y0, int64_t gi, int64_t gj ) {
    FitGradient out{}; bool first = true;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t r, offset;
        if ( !FitResidual( p, s, x0, y0, gi, gj, &r, &offset ) ) { ++out.left; continue; }
        const int64_t a = p.fixed ? 0 : tau;
        const int64_t lo = FitMax( r - a, source.lowZ() - offset );
        const int64_t hi = FitMin( r + a, source.highZ() - offset );
        if ( first ) { out.lo = lo; out.hi = hi; out.rmin = r; out.rmax = r; out.el = r - a; out.eu = r + a; first = false; }
        else {
            out.lo = FitMax( out.lo, lo ); out.hi = FitMin( out.hi, hi );
            out.rmin = FitMin( out.rmin, r ); out.rmax = FitMax( out.rmax, r );
            out.el = FitMax( out.el, r - a ); out.eu = FitMin( out.eu, r + a );
        }
    }
    return out; // Both axis pairs exist, so at least one on-lattice point joined.
}
template<class Source>
inline FitScore FitEvaluate( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                             int64_t gi, int64_t gj, int64_t z0, uint32_t left, bool diagnosis ) {
    FitScore score{}; score.valid = true; score.left = left; score.gi = gi; score.gj = gj; score.z0 = z0;
    uint64_t feasibleSum = 0;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t r, offset;
        if ( !FitResidual( p, s, x0, y0, gi, gj, &r, &offset ) ) { continue; }
        const int64_t move = FitAbs( z0 - r ); score.mmax = FitMax( score.mmax, move );
        if ( diagnosis ) {
            const int64_t excess = FitMax( 0, move - ( p.fixed ? 0 : tau ) );
            score.emax = FitMax( score.emax, excess );
            score.esum = exact::detail::Add( score.esum, exact::detail::FromI64( excess ) );
            score.msum = exact::detail::Add( score.msum, exact::detail::FromI64( move ) );
        } else { feasibleSum += static_cast<uint64_t>( move ); }
    }
    if ( !diagnosis ) { score.msum = exact::detail::FromI64( static_cast<int64_t>( feasibleSum ) ); }
    return score;
}
inline bool FitMakeKey( int32_t s, int64_t x0, int64_t y0, const FitScore& score, Plane* key ) {
    const int64_t d = int64_t( s ) * score.z0 - score.gi * x0 - score.gj * y0;
    if ( exact::detail::CanonPlane( exact::detail::FromI64( -score.gi ), exact::detail::FromI64( -score.gj ),
             exact::detail::FromI64( s ), exact::detail::FromI64( d ), key, nullptr ) != OK ) { return false; }
    Triple triple{};
    if ( CanonicalTriple( *key, 1, &triple ) != OK ) { return false; }
#ifdef EXACT_TEST_FIT_ACCEPT_KEY
    if ( !EXACT_TEST_FIT_ACCEPT_KEY( *key ) ) { return false; }
#endif
    return true;
}
template<class Source>
inline int64_t FitExcessSlope( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                              int64_t gi, int64_t gj, int64_t z0 ) {
    int64_t slope = 0;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t r, offset;
        if ( !FitResidual( p, s, x0, y0, gi, gj, &r, &offset ) ) { continue; }
        const int64_t a = p.fixed ? 0 : tau;
        if ( z0 < r - a ) { --slope; } else if ( z0 >= r + a ) { ++slope; }
    }
    return slope;
}
template<class Source>
inline int64_t FitSlopeBoundary( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                                int64_t gi, int64_t gj, int64_t lo, int64_t hi, bool strict ) {
    while ( lo < hi ) {
        const int64_t mid = lo + ( hi - lo ) / 2;
        const int64_t slope = FitExcessSlope( source, s, tau, x0, y0, gi, gj, mid );
        if ( strict ? slope > 0 : slope >= 0 ) { hi = mid; } else { lo = mid + 1; }
    }
    return lo;
}
template<class Source>
inline FitScore FitDiagnosticGradient( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                                      int64_t gi, int64_t gj, const FitGradient& g ) {
    const int64_t excess = FitMax( 0, FitCeil( g.el - g.eu, 2 ) );
    const int64_t lo = g.el - excess, hi = g.eu + excess;
    const int64_t sl = FitSlopeBoundary( source, s, tau, x0, y0, gi, gj, lo, hi, false );
    const int64_t sh = FitSlopeBoundary( source, s, tau, x0, y0, gi, gj, lo, hi, true );
    const int64_t mid = FitFloor( g.rmin + g.rmax, 2 );
    const int64_t a = FitClamp( mid, sl, sh ), b = FitClamp( mid + 1, sl, sh );
    FitScore best = FitEvaluate( source, s, tau, x0, y0, gi, gj, a, g.left, true );
    if ( b != a ) {
        const FitScore other = FitEvaluate( source, s, tau, x0, y0, gi, gj, b, g.left, true );
        if ( FitScoreLess( other, best, true ) ) { best = other; }
    }
    return best;
}
template<class Source>
inline void FitFailureDiags( const Source& source, int32_t s, int64_t tau, int64_t x0, int64_t y0,
                             const FitScore& ref, Diag* d, uint32_t maxD ) {
    if ( maxD == 0 ) { return; }
    if ( ref.emax == 0 ) { d[0] = source.diag( DIAG_OVERFLOW, UINT32_MAX, 0, 0 ); return; }
    bool haveLast = false; int64_t lastE = 0, lastM = 0; uint32_t lastK = 0;
    for ( uint32_t out = 0; out < maxD; ++out ) {
        bool found = false; int64_t bestE = 0, bestM = 0, allowance = 0; uint32_t bestK = 0;
        for ( uint32_t k = source.first; k < source.end; ++k ) {
            if ( !source.active( k ) ) { continue; }
            const FitNode p = source.get( k ); int64_t r, offset;
            if ( !FitResidual( p, s, x0, y0, ref.gi, ref.gj, &r, &offset ) ) { continue; }
            const int64_t m = FitAbs( ref.z0 - r ), a = p.fixed ? 0 : tau, e = FitMax( 0, m - a );
            if ( e == 0 ) { continue; }
            if ( haveLast && !( e < lastE || ( e == lastE && ( m < lastM || ( m == lastM && k > lastK ) ) ) ) ) { continue; }
            if ( !found || e > bestE || ( e == bestE && ( m > bestM || ( m == bestM && k < bestK ) ) ) ) {
                found = true; bestE = e; bestM = m; bestK = k; allowance = a;
            }
        }
        if ( !found ) { break; }
        d[out] = source.diag( DIAG_RANGE, bestK, bestM, allowance );
        haveLast = true; lastE = bestE; lastM = bestM; lastK = bestK;
    }
}

// F8 (wave 2): the gj range a gi leaves to the main search. For two on-lattice points p, q (always admitted, offsets exact)
// r_q - r_p = dz - gi di - gj dj, and
// - g.lo <= g.hi needs |r_p - r_q| <= a_p + a_q (a = 0 fixed, tau otherwise): a gradient that fails is one the main loop
//   skips as g.lo > g.hi;
// - a move of at most M at both needs |r_p - r_q| <= 2 M: with a best of left 0 and max move M (cap = 2 M), a gradient that
//   fails has every candidate's max move above M, so it never beats the best (left >= 0 is compared first, then max move)
//   and the main loop breaks out of it unchanged.
// Necessary conditions only, so any subset of the points serves: the first 16 on-lattice points (lattice (i, j, z, a)).
struct FitLatticePoint { int64_t i, j, z, a; };
inline bool FitPrune( const FitLatticePoint* pts, uint32_t n, int64_t gi, int64_t cap, int64_t* gjLo, int64_t* gjHi ) {
    for ( uint32_t p = 0; p < n; ++p ) {
        for ( uint32_t q = p + 1; q < n; ++q ) {
            int64_t di = pts[q].i - pts[p].i, dj = pts[q].j - pts[p].j, dz = pts[q].z - pts[p].z;
            const int64_t width = FitMin( pts[p].a + pts[q].a, cap );
            if ( dj < 0 ) { di = -di; dj = -dj; dz = -dz; }
            const int64_t c = dz - gi * di;
            if ( dj == 0 ) {
                if ( c > width || c < -width ) { return false; }
                continue;
            }
            *gjLo = FitMax( *gjLo, FitCeil( c - width, dj ) ); *gjHi = FitMin( *gjHi, FitFloor( c + width, dj ) );
            if ( *gjLo > *gjHi ) { return false; }
        }
    }
    return true;
}
// F8 (wave 2): the on-lattice points of a source by row (j, i, index) or by column (i, j, index), as indices in a caller's
// int32 scratch; a heap sort, so no allocation.
template<class Source>
inline bool FitLatticeLess( const Source& source, int32_t s, bool byRow, uint32_t a, uint32_t b ) {
    const FitLattice p = FitLocate( source.get( a ), s ), q = FitLocate( source.get( b ), s );
    const int64_t p0 = byRow ? p.j : p.i, q0 = byRow ? q.j : q.i, p1 = byRow ? p.i : p.j, q1 = byRow ? q.i : q.j;
    return p0 != q0 ? p0 < q0 : ( p1 != q1 ? p1 < q1 : a < b );
}
template<class Source>
inline void FitSortLattice( const Source& source, int32_t s, bool byRow, int32_t* a, uint32_t n ) {
    const auto less = [&]( int32_t x, int32_t y ) { return FitLatticeLess( source, s, byRow, uint32_t( x ), uint32_t( y ) ); };
    const auto sift = [&]( uint32_t node, uint32_t end ) {
        while ( node < end / 2 ) {
            uint32_t child = node * 2 + 1;
            if ( child + 1 < end && less( a[child], a[child + 1] ) ) { ++child; }
            if ( !less( a[node], a[child] ) ) { break; }
            const int32_t t = a[node]; a[node] = a[child]; a[child] = t; node = child;
        }
    };
    for ( uint32_t i = n / 2; i; --i ) { sift( i - 1, n ); }
    for ( uint32_t end = n; end > 1; --end ) { const int32_t t = a[0]; a[0] = a[end - 1]; a[end - 1] = t; sift( 0, end - 1 ); }
}
// scratch: null, or room for one int32 a source index (FitPoints passes its newZ and restores it). With it the axis pairs
// are taken row by row and column by column (the same unordered pairs as the all-pairs pass: same j and different i, same i
// and different j), so the pass costs the rows' and columns' pairs, not every pair of points.
template<class Source>
inline Status FitSearch( const Source& source, int32_t s, int32_t tolerance,
                         FitScore* result, int64_t* x0, int64_t* y0, Diag* d, uint32_t maxD, int32_t* scratch = nullptr ) {
    const int64_t tau = tolerance;
    // P7 status precedence: all Point-budget checks precede every lattice check.
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); int64_t value = 0, limit = 0;
        if ( FitAbs( p.x ) > 132096 ) { value = p.x; limit = 132096; }
        else if ( FitAbs( p.y ) > 132096 ) { value = p.y; limit = 132096; }
        else if ( FitAbs( p.z ) > 262143 ) { value = p.z; limit = 262143; }
        if ( limit ) { if ( maxD ) { d[0] = source.diag( DIAG_RANGE, k, value, limit ); } return OUT_OF_RANGE; }
    }
    bool first = true;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); const FitLattice a = FitLocate( p, s );
        const int64_t ax = FitAbs( a.dx ), ay = FitAbs( a.dy );
        const int64_t limit = p.displaced ? s / 2 - 1 : 0;
        if ( ax > limit || ay > limit ) {
            if ( maxD ) { d[0] = source.diag( DIAG_DISPLACE, k, ax > limit ? ax : ay, limit ); }
            return BADINPUT;
        }
        if ( first ) { *x0 = a.i * s; *y0 = a.j * s; first = false; }
        else { *x0 = FitMin( *x0, a.i * s ); *y0 = FitMin( *y0, a.j * s ); }
    }
    // F8 (wave 2): beside the box (2 tau a pair) the same pairs give the tight box (a_p + a_q a pair, inside the box), and the
    // first 16 on-lattice points are kept for FitPrune; the main search visits the tight box less what FitPrune removes, each
    // removed gradient one that changes nothing there, in the same order. The box still decides BADINPUT and the diagnosis.
    FitAxis axisI{}, axisJ{}, tightI{}, tightJ{};
    FitLatticePoint lattice[16]; uint32_t numLattice = 0, numOn = 0;
    for ( uint32_t k = source.first; k < source.end; ++k ) {
        if ( !source.active( k ) ) { continue; }
        const FitNode p = source.get( k ); const FitLattice a = FitLocate( p, s );
        if ( !FitOnLattice( a ) ) { continue; }
        const int64_t ap = p.fixed ? 0 : tau;
        if ( numLattice < 16 ) { lattice[numLattice++] = { a.i, a.j, p.z, ap }; }
        if ( scratch ) { scratch[numOn++] = int32_t( k ); continue; }
        for ( uint32_t l = k + 1; l < source.end; ++l ) {
            if ( !source.active( l ) ) { continue; }
            const FitNode q = source.get( l ); const FitLattice b = FitLocate( q, s );
            if ( !FitOnLattice( b ) ) { continue; }
            const int64_t width = ap + ( q.fixed ? 0 : tau );
            if ( a.j == b.j && a.i != b.i ) { FitBound( &axisI, q.z - p.z, b.i - a.i, tau ); FitBoundWidth( &tightI, q.z - p.z, b.i - a.i, width ); }
            if ( a.i == b.i && a.j != b.j ) { FitBound( &axisJ, q.z - p.z, b.j - a.j, tau ); FitBoundWidth( &tightJ, q.z - p.z, b.j - a.j, width ); }
        }
    }
    for ( uint32_t pass = 0; scratch && pass < 2; ++pass ) {
        const bool byRow = pass == 0; FitAxis& axis = byRow ? axisI : axisJ; FitAxis& tight = byRow ? tightI : tightJ;
        FitSortLattice( source, s, byRow, scratch, numOn );
        for ( uint32_t lineFirst = 0, lineEnd = 0; lineFirst < numOn; lineFirst = lineEnd ) {
            const FitLattice head = FitLocate( source.get( uint32_t( scratch[lineFirst] ) ), s );
            for ( lineEnd = lineFirst + 1; lineEnd < numOn; ++lineEnd ) {
                const FitLattice c = FitLocate( source.get( uint32_t( scratch[lineEnd] ) ), s );
                if ( byRow ? c.j != head.j : c.i != head.i ) { break; }
            }
            for ( uint32_t x = lineFirst; x < lineEnd; ++x ) {
                const FitNode p = source.get( uint32_t( scratch[x] ) ); const FitLattice a = FitLocate( p, s );
                const int64_t ap = p.fixed ? 0 : tau;
                for ( uint32_t y = x + 1; y < lineEnd; ++y ) {
                    const FitNode q = source.get( uint32_t( scratch[y] ) ); const FitLattice b = FitLocate( q, s );
                    const int64_t delta = byRow ? b.i - a.i : b.j - a.j;
                    if ( !delta ) { continue; }
                    FitBound( &axis, q.z - p.z, delta, tau ); FitBoundWidth( &tight, q.z - p.z, delta, ap + ( q.fixed ? 0 : tau ) );
                }
            }
        }
    }
    if ( !axisI.set || !axisJ.set ) {
        if ( maxD ) { d[0] = source.diag( DIAG_RANGE, UINT32_MAX, INT32_MAX, 1 << 20 ); }
        return BADINPUT;
    }
    const uint64_t wi = axisI.lo > axisI.hi ? 0 : static_cast<uint64_t>( axisI.hi - axisI.lo + 1 );
    const uint64_t wj = axisJ.lo > axisJ.hi ? 0 : static_cast<uint64_t>( axisJ.hi - axisJ.lo + 1 );
    if ( wi && wj && ( wi > ( UINT64_C(1) << 20 ) / wj ) ) {
        const int64_t count = wi > uint64_t( INT32_MAX ) / wj ? INT32_MAX : static_cast<int64_t>( wi * wj );
        if ( maxD ) { d[0] = source.diag( DIAG_RANGE, UINT32_MAX, count, 1 << 20 ); }
        return BADINPUT;
    }
    FitScore best{};
    if ( wi && wj ) {
        const int64_t iLo = FitMax( axisI.lo, tightI.lo ), iHi = FitMin( axisI.hi, tightI.hi );
        const int64_t jLo = FitMax( axisJ.lo, tightJ.lo ), jHi = FitMin( axisJ.hi, tightJ.hi );
        for ( int64_t gi = iLo; gi <= iHi; ++gi ) {
            int64_t gjLo = jLo, gjHi = jHi;
            const int64_t cap = best.valid && best.left == 0 ? 2 * best.mmax : INT64_MAX;
            if ( !FitPrune( lattice, numLattice, gi, cap, &gjLo, &gjHi ) ) { continue; }
            for ( int64_t gj = gjLo; gj <= gjHi; ++gj ) {
                const FitGradient g = FitGradientInfo( source, s, tau, *x0, *y0, gi, gj );
                if ( g.lo > g.hi || ( best.valid && g.left > best.left ) ) { continue; }
                const int64_t mid = FitFloor( g.rmin + g.rmax, 2 );
                int64_t left = FitClamp( mid, g.lo, g.hi ), right = left + 1;
                while ( left >= g.lo || right <= g.hi ) {
                    FitScore a{}, b{};
                    if ( left >= g.lo ) { a = FitEvaluate( source, s, tau, *x0, *y0, gi, gj, left, g.left, false ); }
                    if ( right <= g.hi ) { b = FitEvaluate( source, s, tau, *x0, *y0, gi, gj, right, g.left, false ); }
                    const bool takeLeft = a.valid && ( !b.valid || FitScoreLess( a, b, false ) );
                    FitScore candidate = takeLeft ? a : b;
                    if ( !FitScoreLess( candidate, best, false ) ) { break; }
                    if ( FitMakeKey( s, *x0, *y0, candidate, &candidate.key ) ) { best = candidate; break; }
                    if ( takeLeft ) { --left; } else { ++right; }
                }
            }
        }
    }
    if ( best.valid ) { *result = best; return OK; }
    // F8 (wave 2): the diagnosis below only feeds FitFailureDiags, which writes nothing when maxD is 0.
    if ( !maxD ) { return DEGENERATE; }
    if ( !wi ) { axisI.lo = axisI.hi = FitEmptyAxis( axisI ); }
    if ( !wj ) { axisJ.lo = axisJ.hi = FitEmptyAxis( axisJ ); }
    FitScore reference{};
    for ( int64_t gi = axisI.lo; gi <= axisI.hi; ++gi ) {
        for ( int64_t gj = axisJ.lo; gj <= axisJ.hi; ++gj ) {
            const FitGradient g = FitGradientInfo( source, s, tau, *x0, *y0, gi, gj );
            if ( reference.valid && g.left > reference.left ) { continue; }
            const FitScore candidate = FitDiagnosticGradient( source, s, tau, *x0, *y0, gi, gj, g );
            if ( FitScoreLess( candidate, reference, true ) ) { reference = candidate; }
        }
    }
    FitFailureDiags( source, s, tau, *x0, *y0, reference, d, maxD );
    return DEGENERATE;
}
} // namespace detail

inline Status FitPoints( const FitPoint* pts, uint32_t n, int32_t step, int32_t tolerance,
                         int32_t* newZ, uint8_t* joined, Plane* key, Diag* d, uint32_t maxD ) {
    detail::FitClearDiags( d, maxD );
    if ( key ) { *key = Plane{}; }
    if ( newZ && pts ) { for ( uint32_t k = 0; k < n; ++k ) { newZ[k] = pts[k].z; } }
    if ( joined ) { for ( uint32_t k = 0; k < n; ++k ) { joined[k] = 0; } }
    if ( !pts || !newZ || !joined || !key || ( maxD && !d ) || n == 0 ||
         ( step != 64 && step != 128 && step != 256 ) || tolerance < 0 ) { return BADINPUT; }
    for ( uint32_t k = 0; k < n; ++k ) { if ( pts[k].fixed > 1 || pts[k].displaced > 1 ) { return BADINPUT; } }
    const detail::FitPointSource source{ pts, 0, n };
    detail::FitScore best{}; int64_t x0 = 0, y0 = 0;
    const Status status = detail::FitSearch( source, step, tolerance, &best, &x0, &y0, d, maxD, newZ );
    for ( uint32_t k = 0; k < n; ++k ) { newZ[k] = pts[k].z; }   // F8: newZ was FitSearch's scratch
    if ( status != OK ) { return status; }
    *key = best.key;
    for ( uint32_t k = 0; k < n; ++k ) {
        int64_t r, offset;
        if ( detail::FitResidual( source.get( k ), step, x0, y0, best.gi, best.gj, &r, &offset ) ) {
            newZ[k] = static_cast<int32_t>( best.z0 + offset ); joined[k] = 1;
        }
    }
    return OK;
}

inline Status FitRegion( Tile* t, const uint32_t* caps, uint32_t numCaps, int32_t tolerance,
                         int16_t* newZ, Diag* d, uint32_t maxD ) {
    detail::FitClearDiags( d, maxD );
    if ( t && t->samples && newZ ) { for ( uint32_t k = 0; k < t->numSamples; ++k ) { newZ[k] = t->samples[k].z; } }
    if ( !t || !caps || !newZ || !t->samples || !t->spans || ( maxD && !d ) || numCaps == 0 || tolerance < 0 ||
         ( t->step != 64 && t->step != 128 && t->step != 256 ) ) { return BADINPUT; }
    for ( uint32_t k = 0; k < numCaps; ++k ) {
        const uint32_t span = caps[k] >> 1, start = ( caps[k] & 1 ) ? 0 : 3;
        if ( span >= t->numSpans ) { return BADINPUT; }
        for ( uint32_t v = 0; v < 3; ++v ) { if ( t->spans[span].sample[start + v] >= t->numSamples ) { return BADINPUT; } }
    }
    for ( uint32_t k = 0; k < t->numSamples; ++k ) { newZ[k] = 0; }
    uint32_t first = t->numSamples, end = 0;
    for ( uint32_t k = 0; k < numCaps; ++k ) {
        const Span& span = t->spans[caps[k] >> 1]; const uint32_t start = ( caps[k] & 1 ) ? 0 : 3;
        for ( uint32_t v = 0; v < 3; ++v ) {
            const uint32_t index = span.sample[start + v]; newZ[index] = 1;
            if ( index < first ) { first = index; } if ( index >= end ) { end = index + 1; }
        }
    }
    const detail::FitRegionSource source{ t, newZ, first, end };
    detail::FitScore best{}; int64_t x0 = 0, y0 = 0;
    const Status status = detail::FitSearch( source, t->step, tolerance, &best, &x0, &y0, d, maxD );
    // Replacing a marker cannot affect another index, so no second scratch pass.
    for ( uint32_t k = 0; k < t->numSamples; ++k ) {
        const bool member = newZ[k] != 0; newZ[k] = t->samples[k].z;
        if ( status == OK && member ) {
            int64_t r, offset;
            if ( detail::FitResidual( source.get( k ), t->step, x0, y0, best.gi, best.gj, &r, &offset ) ) {
                newZ[k] = static_cast<int16_t>( best.z0 + offset - t->origin[2] );
            }
        }
    }
    return status;
}

}} // namespace exact::terrain
#endif // EXACT_PART_T4_FIT_H
