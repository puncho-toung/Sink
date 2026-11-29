// ExactTerrain part XSplit -- the crossing-trace split (M2.12, Astra 2; plan rev R section 3.3). Derivation and deliberate
// skips: stages/2C-2/replan/astra-2/ASSUMPTIONS.md. Detail only: WP2.10 calls XSplitTriangle from FoldTile behind
// terrain_xsplit (default 0, rev R section 4).
#ifndef EXACT_PART_XSPLIT_H
#define EXACT_PART_XSPLIT_H

#include <cstdint>
#include <cstddef>
#include "C1_arith.h"
#include "C2_triple.h"

namespace exact {
namespace terrain {
namespace detail {

struct XLine { int32_t h0, h1; };
// Geometry is one undisplaced TC3 triangle. Each other[k] contains only the
// cap traces of the single opposite TC4-valid triangle, in arbitrary order;
// crossing traces within that set are invalid input (caller precondition).
struct XTriIn {
    int64_t vx[3], vy[3];
    uint32_t numSpans;
    const int32_t ( *bot )[3];
    const int32_t ( *top )[3];
    // Optional pairs [2*span + TOP(0)/BOTTOM(1)]; both pointers or neither.
    const Plane* capKey;
    const int8_t* capOrient;
    uint32_t numOther[3];
    const XLine* other[3];
};

struct XRat { int64_t p, q; };
struct XPoint { int64_t x, y, w; }; // reduced homogeneous XY; w positive
struct XSide { Plane key; int32_t orient, role, buried; };
// The old TC9 uint8 piece rank is insufficient: 16-span stress gives 512
// pieces per span. The integrating fold must use at least a uint16 rank.
struct XPiece {
    uint32_t span, numSides;
    XPoint vertex[3];
    int32_t latticeFace[3];       // footprint edge i -> (i+1)%3; -1 is a cut
    XSide side[5];               // sorted TC7: role, key, orientation
};
struct XStats {
    uint32_t activeFaces, crossings, distinct, accepted, skipped;
    uint32_t skipDen, skipDistance, skipHeight;
};
constexpr uint32_t X_MAX_SPANS = 16;
constexpr uint32_t X_MAX_LINES = 32;
constexpr uint32_t X_MAX_CROSSINGS = X_MAX_LINES * X_MAX_LINES;
constexpr uint32_t X_MAX_PIECES = X_MAX_SPANS * ( 3 * X_MAX_CROSSINGS + 3 );
struct XScratch {
    XRat candidate[X_MAX_CROSSINGS];
    XRat accepted[3][X_MAX_CROSSINGS]; // canonical face direction, ascending
    uint32_t numAccepted[3];
    XLine lines[2 * X_MAX_LINES];
};

inline int64_t XAbs( int64_t v ) { return v < 0 ? -v : v; }
inline XRat XFraction( int64_t p, int64_t q ) {
    if ( q < 0 ) { p = -p; q = -q; }
    const int64_t g = static_cast<int64_t>( exact::detail::Gcd64(
        exact::detail::AbsU64( p ), static_cast<uint64_t>( q ) ) );
    return { p / g, q / g };
}
inline XPoint XReducePoint( int64_t x, int64_t y, int64_t w ) {
    const int64_t g = static_cast<int64_t>( exact::detail::Gcd64(
        exact::detail::Gcd64( exact::detail::AbsU64( x ), exact::detail::AbsU64( y ) ),
        static_cast<uint64_t>( w ) ) );
    return { x / g, y / g, w / g };
}
inline bool XRatLess( const XRat& a, const XRat& b ) {
    return a.p * b.q < b.p * a.q; // operands below 2^17, product below 2^34
}
inline bool XForward( const XTriIn& in, uint32_t k ) {
    const uint32_t j = ( k + 1 ) % 3;
    return in.vy[k] < in.vy[j] || ( in.vy[k] == in.vy[j] && in.vx[k] < in.vx[j] );
}
inline bool XFarEnough( XRat a, XRat b, int64_t length2 ) {
    // The numerator and denominator are below 2^34; the final product <2^87.
    const int64_t n = a.p * b.q - b.p * a.q, d = a.q * b.q;
    bool overflow = false;
    const I128 square = exact::Mul( n, n );
    const I128 lhs = exact::detail::MulI64( square, 4 * length2, &overflow );
    return !overflow && exact::Cmp( lhs, exact::Mul( d, d ) ) >= 0;
}

inline Status XValidateInput( const XTriIn& in ) {
    if ( in.numSpans > X_MAX_SPANS || ( in.numSpans != 0 && ( in.bot == nullptr || in.top == nullptr ) ) ||
        ( ( in.capKey == nullptr ) != ( in.capOrient == nullptr ) ) ) { return BADINPUT; }
    int64_t minx = in.vx[0], maxx = in.vx[0], miny = in.vy[0], maxy = in.vy[0];
    for ( uint32_t v = 0; v < 3; ++v ) {
        if ( !exact::detail::PointBudget( { in.vx[v], in.vy[v], 0 } ) ) { return OUT_OF_RANGE; }
        if ( XAbs( in.vx[v] ) > 131072 || XAbs( in.vy[v] ) > 131072 ) { return OUT_OF_RANGE; }
        if ( in.vx[v] < minx ) { minx = in.vx[v]; }
        if ( in.vx[v] > maxx ) { maxx = in.vx[v]; }
        if ( in.vy[v] < miny ) { miny = in.vy[v]; }
        if ( in.vy[v] > maxy ) { maxy = in.vy[v]; }
    }
    const int64_t step = maxx - minx;
    if ( ( step != 128 && step != 256 ) || maxy - miny != step || minx % step != 0 || miny % step != 0 ) {
        return BADINPUT;
    }
    for ( uint32_t v = 0; v < 3; ++v ) {
        if ( ( in.vx[v] != minx && in.vx[v] != maxx ) || ( in.vy[v] != miny && in.vy[v] != maxy ) ) {
            return BADINPUT;
        }
    }
    const int64_t det = ( in.vx[1] - in.vx[0] ) * ( in.vy[2] - in.vy[0] ) -
        ( in.vy[1] - in.vy[0] ) * ( in.vx[2] - in.vx[0] );
    if ( det != step * step ) { return BADINPUT; }
    for ( uint32_t s = 0; s < in.numSpans; ++s ) {
        int64_t maxThickness = 0;
        for ( uint32_t v = 0; v < 3; ++v ) {
            if ( XAbs( in.bot[s][v] ) >= ( INT64_C(1) << 18 ) ||
                XAbs( in.top[s][v] ) >= ( INT64_C(1) << 18 ) ) { return OUT_OF_RANGE; }
            const int64_t h = static_cast<int64_t>( in.top[s][v] ) - in.bot[s][v];
            if ( h < 0 || ( s != 0 && in.top[s - 1][v] > in.bot[s][v] ) ) { return BADINPUT; }
            if ( h > maxThickness ) { maxThickness = h; }
            for ( uint32_t j = 0; j < v; ++j ) {
                if ( XAbs( static_cast<int64_t>( in.bot[s][v] ) - in.bot[s][j] ) > 65535 ||
                    XAbs( static_cast<int64_t>( in.top[s][v] ) - in.top[s][j] ) > 65535 ) { return OUT_OF_RANGE; }
            }
        }
        if ( maxThickness < 4 ) { return BADINPUT; }
    }
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( in.numOther[k] > X_MAX_LINES || ( in.numOther[k] != 0 && in.other[k] == nullptr ) ) { return BADINPUT; }
        for ( uint32_t j = 0; j < in.numOther[k]; ++j ) {
            const XLine& l = in.other[k][j];
            if ( XAbs( l.h0 ) >= ( INT64_C(1) << 18 ) || XAbs( l.h1 ) >= ( INT64_C(1) << 18 ) ||
                XAbs( static_cast<int64_t>( l.h1 ) - l.h0 ) > 65535 ) { return OUT_OF_RANGE; }
        }
    }
    return OK;
}

inline void XChooseFace( const XTriIn& in, uint32_t k, XScratch* scratch, XStats* stats ) {
    const uint32_t j = ( k + 1 ) % 3;
    const bool forward = XForward( in, k );
    const uint32_t a = forward ? k : j, b = forward ? j : k;
    uint32_t nl = 0;
    for ( uint32_t s = 0; s < in.numSpans; ++s ) {
        scratch->lines[nl++] = { in.bot[s][a], in.bot[s][b] };
        scratch->lines[nl++] = { in.top[s][a], in.top[s][b] };
    }
    const uint32_t own = nl;
    for ( uint32_t l = 0; l < in.numOther[k]; ++l ) {
        const XLine& line = in.other[k][l];
        scratch->lines[nl++] = forward ? line : XLine{ line.h1, line.h0 };
    }
    uint32_t count = 0;
    for ( uint32_t l = 0; l < own; ++l ) {
        for ( uint32_t m = own; m < nl; ++m ) {
            const int64_t d0 = static_cast<int64_t>( scratch->lines[l].h0 ) - scratch->lines[m].h0;
            const int64_t d1 = static_cast<int64_t>( scratch->lines[l].h1 ) - scratch->lines[m].h1;
            if ( ( d0 < 0 && d1 > 0 ) || ( d0 > 0 && d1 < 0 ) ) {
                ++stats->crossings;
                scratch->candidate[count++] = XFraction( d0, d0 - d1 );
            }
        }
    }
    for ( uint32_t i = 1; i < count; ++i ) {
        const XRat value = scratch->candidate[i];
        uint32_t at = i;
        while ( at != 0 && XRatLess( value, scratch->candidate[at - 1] ) ) {
            scratch->candidate[at] = scratch->candidate[at - 1]; --at;
        }
        scratch->candidate[at] = value;
    }
    const int64_t dx = in.vx[j] - in.vx[k], dy = in.vy[j] - in.vy[k];
    const int64_t length2 = dx * dx + dy * dy;
    XRat last = { 0, 1 };
    scratch->numAccepted[k] = 0;
    for ( uint32_t i = 0; i < count; ++i ) {
        const XRat t = scratch->candidate[i];
        if ( i != 0 && t.p == scratch->candidate[i - 1].p && t.q == scratch->candidate[i - 1].q ) { continue; }
        ++stats->distinct;
        if ( t.q % 3 == 0 ) { ++stats->skipDen; ++stats->skipped; continue; }
        if ( !XFarEnough( t, { 0, 1 }, length2 ) || !XFarEnough( t, { 1, 1 }, length2 ) ||
            !XFarEnough( t, last, length2 ) ) { ++stats->skipDistance; ++stats->skipped; continue; }
        bool close = false;
        for ( uint32_t l = 0; l < nl && !close; ++l ) {
            const int64_t lh = scratch->lines[l].h0 * t.q +
                ( static_cast<int64_t>( scratch->lines[l].h1 ) - scratch->lines[l].h0 ) * t.p;
            for ( uint32_t m = 0; m < l; ++m ) {
                const int64_t mh = scratch->lines[m].h0 * t.q +
                    ( static_cast<int64_t>( scratch->lines[m].h1 ) - scratch->lines[m].h0 ) * t.p;
                if ( lh != mh && 2 * XAbs( lh - mh ) < t.q ) { close = true; break; }
            }
        }
        if ( close ) { ++stats->skipHeight; ++stats->skipped; continue; }
        scratch->accepted[k][scratch->numAccepted[k]++] = t;
        ++stats->accepted;
        last = t;
    }
    if ( scratch->numAccepted[k] != 0 ) { ++stats->activeFaces; }
}

inline XPoint XVertex( const XTriIn& in, uint32_t v ) { return { in.vx[v], in.vy[v], 1 }; }
inline XPoint XBoundaryPoint( const XTriIn& in, uint32_t k, uint32_t i, const XScratch& scratch ) {
    const uint32_t j = ( k + 1 ) % 3, count = scratch.numAccepted[k];
    if ( i == 0 ) { return XVertex( in, k ); }
    if ( i == count + 1 ) { return XVertex( in, j ); }
    const bool forward = XForward( in, k );
    XRat t = scratch.accepted[k][forward ? i - 1 : count - i];
    if ( !forward ) { t.p = t.q - t.p; }
    return XReducePoint( in.vx[k] * t.q + ( in.vx[j] - in.vx[k] ) * t.p,
        in.vy[k] * t.q + ( in.vy[j] - in.vy[k] ) * t.p, t.q );
}
inline int XFindFace( const XTriIn& in, const XPoint& a, const XPoint& b ) {
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t j = ( k + 1 ) % 3;
        const int64_t dx = in.vx[j] - in.vx[k], dy = in.vy[j] - in.vy[k];
        if ( dx * ( a.y - in.vy[k] * a.w ) == dy * ( a.x - in.vx[k] * a.w ) &&
            dx * ( b.y - in.vy[k] * b.w ) == dy * ( b.x - in.vx[k] * b.w ) ) { return static_cast<int>( k ); }
    }
    return -1;
}
inline int64_t XThicknessNumer( const XTriIn& in, uint32_t s, const XPoint& p ) {
    const int64_t dx1 = in.vx[1] - in.vx[0], dy1 = in.vy[1] - in.vy[0];
    const int64_t dx2 = in.vx[2] - in.vx[0], dy2 = in.vy[2] - in.vy[0];
    const int64_t det = dx1 * dy2 - dy1 * dx2;
    const int64_t x = p.x - in.vx[0] * p.w, y = p.y - in.vy[0] * p.w;
    const int64_t h0 = static_cast<int64_t>( in.top[s][0] ) - in.bot[s][0];
    const int64_t h1 = static_cast<int64_t>( in.top[s][1] ) - in.bot[s][1];
    const int64_t h2 = static_cast<int64_t>( in.top[s][2] ) - in.bot[s][2];
    return h0 * det * p.w + ( h1 - h0 ) * ( x * dy2 - y * dx2 ) + ( h2 - h0 ) * ( dx1 * y - dy1 * x );
}
inline bool XPlaneEqual( const Plane& a, const Plane& b ) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}
inline bool XSideLess( const XSide& a, const XSide& b ) {
    if ( a.role != b.role ) { return a.role < b.role; }
    if ( a.key.a != b.key.a ) { return a.key.a < b.key.a; }
    if ( a.key.b != b.key.b ) { return a.key.b < b.key.b; }
    if ( a.key.c != b.key.c ) { return a.key.c < b.key.c; }
    if ( a.key.d != b.key.d ) { return a.key.d < b.key.d; }
    return a.orient < b.orient;
}
inline Status XMakePiece( const XTriIn& in, uint32_t s, const XPoint p[3], const Plane caps[2], XPiece* out ) {
    XPiece piece = {};
    piece.span = s;
    piece.numSides = 2;
    piece.side[0] = { caps[0], 1, 0, 0 };
    piece.side[1] = { caps[1], -1, 1, 0 };
    for ( uint32_t e = 0; e < 3; ++e ) {
        piece.vertex[e] = p[e];
        const XPoint& a = p[e];
        const XPoint& b = p[( e + 1 ) % 3];
        const int k = XFindFace( in, a, b );
        piece.latticeFace[e] = k;
        if ( XThicknessNumer( in, s, a ) == 0 && XThicknessNumer( in, s, b ) == 0 ) { continue; }
        XSide side = {};
        const I128 aa = exact::detail::Sub( exact::Mul( b.y, a.w ), exact::Mul( a.y, b.w ) );
        const I128 bb = exact::detail::Sub( exact::Mul( a.x, b.w ), exact::Mul( b.x, a.w ) );
        const I128 dd = exact::detail::Sub( exact::Mul( a.x, b.y ), exact::Mul( a.y, b.x ) );
        int orient = 0;
        const Status status = exact::detail::CanonPlane( aa, bb, exact::detail::FromI64( 0 ), dd, &side.key, &orient );
        if ( status != OK ) { return status; }
        if ( XAbs( side.key.a ) >= ( INT64_C(1) << 18 ) || XAbs( side.key.b ) >= ( INT64_C(1) << 18 ) ) {
            return OUT_OF_RANGE;
        }
        side.orient = orient;
        side.role = k < 0 ? 5 : 2 + k;
        side.buried = k < 0 ? 1 : 0;
        piece.side[piece.numSides++] = side;
    }
    for ( uint32_t i = 1; i < piece.numSides; ++i ) {
        const XSide side = piece.side[i];
        uint32_t at = i;
        while ( at != 0 && XSideLess( side, piece.side[at - 1] ) ) {
            piece.side[at] = piece.side[at - 1]; --at;
        }
        piece.side[at] = side;
    }
    *out = piece;
    return OK;
}

// Caller owns scratch/output. On CAPACITY no pieces are written; *numPieces is
// the required capacity. On other failure numPieces=0 (partial pieces invalid).
// stats and accepted abscissae are available after a successful face pass.
inline Status XSplitTriangle( const XTriIn& in, XScratch* scratch, XPiece* out, uint32_t maxPieces,
                             uint32_t* numPieces, XStats* stats ) {
    if ( scratch == nullptr || numPieces == nullptr || stats == nullptr || ( maxPieces != 0 && out == nullptr ) ) {
        return BADINPUT;
    }
    *numPieces = 0;
    *stats = {};
    for ( uint32_t k = 0; k < 3; ++k ) { scratch->numAccepted[k] = 0; }
    const Status valid = XValidateInput( in );
    if ( valid != OK ) { return valid; }
    for ( uint32_t k = 0; k < 3; ++k ) { XChooseFace( in, k, scratch, stats ); }
    const uint32_t cells = stats->activeFaces == 0 ? 1 : stats->accepted + ( stats->activeFaces == 1 ? 1 : 3 );
    const uint32_t required = cells * in.numSpans;
    if ( required > maxPieces ) { *numPieces = required; return CAPACITY; }
    uint32_t produced = 0;
    for ( uint32_t s = 0; s < in.numSpans; ++s ) {
        Plane caps[2];
        for ( uint32_t cap = 0; cap < 2; ++cap ) {
            const int32_t* h = cap == 0 ? in.top[s] : in.bot[s];
            const Point p0 = { in.vx[0], in.vy[0], h[0] };
            const Point p1 = { in.vx[1], in.vy[1], h[1] };
            const Point p2 = { in.vx[2], in.vy[2], h[2] };
            int orient = 0;
            Status status = PlaneFromPoints( p0, p1, p2, &caps[cap], &orient );
            if ( status != OK ) { return status; }
            if ( in.capKey != nullptr && ( !XPlaneEqual( in.capKey[2 * s + cap], caps[cap] ) ||
                in.capOrient[2 * s + cap] != ( cap == 0 ? 1 : -1 ) ) ) { return BADINPUT; }
            Triple triple;
            status = CanonicalTriple( caps[cap], cap == 0 ? 1 : -1, &triple );
            if ( status != OK ) { return status; }
        }
        if ( stats->activeFaces == 0 ) {
            const XPoint p[3] = { XVertex( in, 0 ), XVertex( in, 1 ), XVertex( in, 2 ) };
            const Status status = XMakePiece( in, s, p, caps, &out[produced++] );
            if ( status != OK ) { return status; }
        } else if ( stats->activeFaces == 1 ) {
            uint32_t k = 0;
            while ( scratch->numAccepted[k] == 0 ) { ++k; }
            for ( uint32_t i = 0; i <= scratch->numAccepted[k]; ++i ) {
                const XPoint p[3] = { XBoundaryPoint( in, k, i, *scratch ),
                    XBoundaryPoint( in, k, i + 1, *scratch ), XVertex( in, ( k + 2 ) % 3 ) };
                const Status status = XMakePiece( in, s, p, caps, &out[produced++] );
                if ( status != OK ) { return status; }
            }
        } else {
            const XPoint center = XReducePoint( in.vx[0] + in.vx[1] + in.vx[2], in.vy[0] + in.vy[1] + in.vy[2], 3 );
            for ( uint32_t k = 0; k < 3; ++k ) {
                for ( uint32_t i = 0; i <= scratch->numAccepted[k]; ++i ) {
                    const XPoint p[3] = { center, XBoundaryPoint( in, k, i, *scratch ), XBoundaryPoint( in, k, i + 1, *scratch ) };
                    const Status status = XMakePiece( in, s, p, caps, &out[produced++] );
                    if ( status != OK ) { return status; }
                }
            }
        }
    }
    *numPieces = produced;
    return OK;
}

} // namespace detail
} // namespace terrain
} // namespace exact
#endif // EXACT_PART_XSPLIT_H
