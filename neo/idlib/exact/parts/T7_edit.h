// ExactTerrain part T7 -- atomic packed-array edits (M2.10).
// Derivation: affine cap differences attain their extrema at the three vertices;
// an unmixed sign therefore proves one ordering over the entire triangle. All
// geometry is decided before packing. A virtual reference is uint32_t, so even
// oldCount == 65535 leaves room for six provisional boundary samples. Two passes
// over the virtual output mark live samples, then pack/remap by sorted keys.
// Caller-owned tails hold the complete candidate; the only commit is an ascending
// copy after Validate. Scratch bytes beyond live counts are unspecified on failure.
// Assumptions: caller pointers address the declared arrays and readable strings;
// mutable array allocations are disjoint; name/material strings and their pointer
// table are immutable storage outside those allocations. At a new coincident
// carve boundary, the first cap in height order supplies its one shared blend.
// Null diagnostics are allowed. Aliased
// diagnostic outputs are rejected without writing them (atomicity wins).
// Rev R (WP2.0): validation is T2m's plain-map rule for one tile (E7Validate, an 8-word index); the contact refusals
// I12/I13 and their approximations, the cell parameters and the line-pinch-only rule are struck (R1, R4): a point
// pinch (one shared sample) is legal; no approximation is offered (round 2: EditApprox and the Ex forms' p and approx gone).
// R2's candidate-only validation optimization contradicts R1: carving away an
// invalid thin span heals the input. Mutators therefore validate input as well as
// candidate, sequentially. Canonicalize alone intentionally repairs input I1.
// No-op calls require a valid input but need no tail capacity or unused IDs.
#ifndef EXACT_PART_T7_EDIT_H
#define EXACT_PART_T7_EDIT_H

#include <cstdint>
#include <cstddef>
#include "T2m_validate.h"

namespace exact { namespace terrain {

// IntervalOp is declared in T0 (SC2.10, Revision 3); the public forms are defined after the detail namespace.
namespace detail {

inline bool E7Overlap( const void* a, uint64_t na, const void* b, uint64_t nb ) {
    if ( !a || !b || !na || !nb ) { return false; }
    const uintptr_t x = reinterpret_cast<uintptr_t>( a ), y = reinterpret_cast<uintptr_t>( b );
    return x <= y ? uint64_t( y - x ) < na : uint64_t( x - y ) < nb;
}
inline bool E7Range( const void* p, uint64_t bytes, size_t alignment ) {
    const uintptr_t x = reinterpret_cast<uintptr_t>( p );
    return ( !bytes || p ) && x % alignment == 0 && bytes <= uint64_t( UINTPTR_MAX - x );
}
inline bool E7OutputSafe( const TileEdit* e, const void* out, size_t bytes ) {
    if ( !out ) { return true; }
    if ( !E7Range( out, bytes, alignof( uint32_t ) ) ) { return false; }
    if ( !e ) { return true; }
    if ( !E7Range( e, sizeof( *e ), alignof( TileEdit ) ) || E7Overlap( e, sizeof( *e ), out, bytes ) ) { return false; }
    if ( !e->t ) { return true; }
    if ( !E7Range( e->t, sizeof( Tile ), alignof( Tile ) ) ) { return false; }
    // Both views matter even when their pointers disagree: the diagnostic for
    // that malformed call must not overwrite either view's live records.
    return !E7Overlap( e->t, sizeof( Tile ), out, bytes ) &&
        !E7Overlap( e->t->cols, uint64_t( e->t->numCols ) * sizeof( Column ), out, bytes ) &&
        !E7Overlap( e->t->spans, uint64_t( e->t->numSpans ) * sizeof( Span ), out, bytes ) &&
        !E7Overlap( e->t->samples, uint64_t( e->t->numSamples ) * sizeof( Sample ), out, bytes ) &&
        !E7Overlap( e->cols, uint64_t( e->t->numCols ) * sizeof( Column ), out, bytes ) &&
        !E7Overlap( e->spans, uint64_t( e->maxSpans ) * sizeof( Span ), out, bytes ) &&
        !E7Overlap( e->samples, uint64_t( e->maxSamples ) * sizeof( Sample ), out, bytes );
}
inline Diag E7Diag( const TileEdit* e, uint32_t code, int64_t a = 0, int64_t b = 0,
                    const Span* span = nullptr ) {
    const bool safe = e && E7Range( e, sizeof( *e ), alignof( TileEdit ) ) && e->t &&
        E7Range( e->t, sizeof( Tile ), alignof( Tile ) );
    return Diag{ code, safe ? e->t->tileId : 0, span ? span->id : 0, 0,
        span ? span->generation : 0, TVSat( a ), TVSat( b ) };
}
inline Status E7Fail( Diag* out, Status status, const Diag& d ) {
    if ( out ) { *out = d; } return status;
}
// The plain map's Validate for one tile, without Validate's 128 KiB index table (n = 1 needs 8 words).
inline uint32_t E7Validate( const Tile* t, Diag* first ) {
    uint32_t table[8]; TileIndex ix{};
    if ( BuildTileIndex( t, 1, table, 8, &ix ) != OK ) { *first = Diag{ DIAG_CANONICAL, 0, 0, 0, 0, 0, 0 }; return 1; }
    return ValidateTile( t, 1, ix, 0, first, 1 );
}
// Byte-copy sort access, verbatim from the shelved C3 (VArray, VSift, VSort): scratch tails get defined C++17 object
// lifetimes when supplied as raw storage. Heap sort; every T7 key is a total order, so the result is unique.
template <class T> struct E7VArray {
    unsigned char* data;
    inline T Get( size_t i ) const {
        T v = {}; unsigned char* dst = reinterpret_cast<unsigned char*>( &v );
        for ( size_t k = 0; k < sizeof( T ); ++k ) { dst[k] = data[i * sizeof( T ) + k]; }
        return v;
    }
    inline void Set( size_t i, const T& v ) const {
        const unsigned char* src = reinterpret_cast<const unsigned char*>( &v );
        for ( size_t k = 0; k < sizeof( T ); ++k ) { data[i * sizeof( T ) + k] = src[k]; }
    }
};
template <class T, class Less> inline void E7VSift( E7VArray<T> a, size_t node, size_t n, const Less& less ) {
    while ( node < n / 2 ) {
        size_t child = node * 2 + 1;
        if ( child + 1 < n && less( a.Get( child ), a.Get( child + 1 ) ) ) { ++child; }
        const T value = a.Get( node ), next = a.Get( child );
        if ( !less( value, next ) ) { break; }
        a.Set( node, next ); a.Set( child, value ); node = child;
    }
}
template <class T, class Less> inline void E7VSort( E7VArray<T> a, size_t n, const Less& less ) {
    for ( size_t i = n / 2; i != 0; --i ) { E7VSift( a, i - 1, n, less ); }
    for ( size_t i = n; i > 1; --i ) {
        const T t = a.Get( 0 ); a.Set( 0, a.Get( i - 1 ) ); a.Set( i - 1, t ); E7VSift( a, 0, i - 1, less );
    }
}
inline bool E7OutputInput( Diag* d, const void* input, uint64_t bytes ) {
    return !E7Overlap( d, sizeof( Diag ), input, bytes );
}
// This inexpensive pass also proves every index subsequently read is in range.
inline Status E7Structure( TileEdit* e, Diag* d ) {
    if ( !e || !E7Range( e, sizeof( *e ), alignof( TileEdit ) ) || !e->t ||
         !E7Range( e->t, sizeof( Tile ), alignof( Tile ) ) ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
    }
    const Tile& t = *e->t;
    if ( t.step != 64 && t.step != 128 && t.step != 256 ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_STEP, t.step, 128 ) );
    }
    const uint32_t n = 1024 / t.step;
    if ( t.numCols != n * n || t.cols != e->cols || t.spans != e->spans || t.samples != e->samples ||
         !e->cols || ( !e->spans && ( t.numSpans || e->maxSpans ) ) ||
         ( !e->samples && ( t.numSamples || e->maxSamples ) ) ||
         t.numSpans > e->maxSpans || t.numSamples > e->maxSamples ||
         t.numSpans > 65535 || t.numSamples > 65535 || !e->nextSpanId || !e->nextSampleId ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
    }
    const void* ptrs[5] = { e, e->t, e->cols, e->spans, e->samples };
    const uint64_t sizes[5] = { sizeof( *e ), sizeof( t ), uint64_t( t.numCols ) * sizeof( Column ),
        uint64_t( e->maxSpans ) * sizeof( Span ), uint64_t( e->maxSamples ) * sizeof( Sample ) };
    const size_t alignment[5] = { alignof( TileEdit ), alignof( Tile ), alignof( Column ), alignof( Span ), alignof( Sample ) };
    for ( uint32_t i = 0; i < 5; ++i ) {
        if ( !E7Range( ptrs[i], sizes[i], alignment[i] ) ) {
            return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
        }
        for ( uint32_t j = 0; j < i; ++j ) { if ( E7Overlap( ptrs[i], sizes[i], ptrs[j], sizes[j] ) ) {
            return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) );
        } }
    }
    uint8_t used[8192] = {};
    for ( uint32_t c = 0; c < t.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        const uint32_t first = t.cols[c].first[tr], count = t.cols[c].count[tr];
        if ( first + count > t.numSpans ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, c, tr ) ); }
        for ( uint32_t i = first; i < first + count; ++i ) {
            if ( TVBit( used, i ) ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, c, tr ) ); }
            TVSet( used, i );
        }
    } }
    for ( uint32_t i = 0; i < t.numSpans; ++i ) { if ( !TVSpanSafe( t, t.spans[i] ) ) {
        return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, 0, 0, &t.spans[i] ) );
    } }
    return OK;
}
inline Status E7Input( TileEdit* e, Diag* d ) {
    Diag first{};
    if ( E7Validate( e->t, &first ) ) { return E7Fail( d, BADINPUT, first ); }
    return OK;
}
inline Status E7Target( TileEdit* e, uint32_t column, uint32_t tri, uint32_t stroke, Diag* d ) {
    if ( column >= e->t->numCols ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, column, e->t->numCols ) ); }
    if ( tri >= 2 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, tri, 2 ) ); }
    if ( !stroke ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, 0, 1 ) ); }
    if ( e->cols[column].flags & COL_HOLE ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, column, tri ) ); }
    return OK;
}

struct E7Span { Span value; uint32_t ref[6]; };
inline E7Span E7From( const Span& s ) {
    E7Span r{}; r.value = s; for ( uint32_t k = 0; k < 6; ++k ) { r.ref[k] = s.sample[k]; } return r;
}
inline bool E7Same( const E7Span& a, const Span& b ) {
    if ( a.value.id != b.id || a.value.flags != b.flags || a.value.lotag != b.lotag || a.value.hitag != b.hitag ) { return false; }
    for ( uint32_t k = 0; k < 6; ++k ) { if ( a.ref[k] != b.sample[k] ) { return false; } }
    for ( uint32_t k = 0; k < 3; ++k ) { if ( a.value.material[k] != b.material[k] ) { return false; } }
    return true;
}
enum E7Kind : uint32_t { E7_INTERVAL, E7_PINCH, E7_DETACH, E7_CANONICAL };
struct E7Job {
    TileEdit* e; E7Kind kind; uint32_t column, tri, stroke;
    Column cols[256]; E7Span target[32]; uint32_t numTarget;
    Sample made[6]; uint32_t madeVertex[6], numMade, numSpanIds;
    uint32_t from[3], to[3], numReplace;
    bool removed[256], pin[289], changed;
};
inline void E7Init( E7Job* j, TileEdit* e, E7Kind kind, uint32_t stroke ) {
    j->e = e; j->kind = kind; j->column = j->tri = 0; j->stroke = stroke;
    j->numTarget = j->numMade = j->numSpanIds = j->numReplace = 0; j->changed = false;
    for ( uint32_t i = 0; i < e->t->numCols; ++i ) { j->cols[i] = e->cols[i]; j->removed[i] = false; }
    for ( uint32_t i = 0; i < 289; ++i ) { j->pin[i] = false; }
}
inline const Sample& E7Sample( const E7Job& j, uint32_t ref ) {
    return ref < j.e->t->numSamples ? j.e->samples[ref] : j.made[ref - j.e->t->numSamples];
}
inline bool E7HoleCorner( const Tile& t, uint32_t v ) {
    const uint32_t n = 1024 / t.step;
    for ( uint32_t c = 0; c < t.numCols; ++c ) { if ( t.cols[c].flags & COL_HOLE ) {
        const uint32_t sw = c / n * ( n + 1 ) + c % n;
        if ( v == sw || v == sw + 1 || v == sw + n + 1 || v == sw + n + 2 ) { return true; }
    } }
    return false;
}
// Existing endpoints take precedence over stroke-sheet reuse, including wedges.
inline uint32_t E7Boundary( E7Job* j, uint32_t k, int16_t z, uint8_t blend ) {
    const Tile& t = *j->e->t; uint32_t vertices[3]; TVTriangle( t, j->column, j->tri, vertices );
    const Column& c = t.cols[j->column];
    for ( uint32_t s = 0; s < c.count[j->tri]; ++s ) { const Span& span = t.spans[c.first[j->tri] + s];
        for ( uint32_t cap = 0; cap < 2; ++cap ) {
            const uint32_t ref = span.sample[k + cap * 3]; if ( t.samples[ref].z == z ) { return ref; }
        }
    }
    // SC2.6 m5 (Revision 3): one sample per (vertex, z) in a tile, so an occupied (vertex, z) is reused whoever wrote it;
    // the stroke's own sample first (SC2.10's rule) when a pre-m5 input still holds duplicates.
    // F8 (wave 2): the view's samples are sorted by (vertex, z) here (a validated input, I1, or E7Build's output), so the
    // samples at (vertex, z) are one run, found by a binary search and scanned in index order as the whole-array scan was.
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) {
        const uint32_t mid = lo + ( hi - lo ) / 2; const Sample& s = t.samples[mid]; const uint32_t v = TVVertex( t, s );
        if ( v < vertices[k] || ( v == vertices[k] && s.z < z ) ) { lo = mid + 1; } else { hi = mid; }
    }
    uint32_t occupied = UINT32_MAX;
    for ( uint32_t i = lo; i < t.numSamples; ++i ) {
        const Sample& s = t.samples[i];
        if ( s.z != z || TVVertex( t, s ) != vertices[k] ) { break; }
        if ( s.generation == j->stroke ) { return i; }
        if ( occupied == UINT32_MAX ) { occupied = i; }
    }
    if ( occupied != UINT32_MAX ) { return occupied; }
    for ( uint32_t i = 0; i < j->numMade; ++i ) {
        if ( j->madeVertex[i] == vertices[k] && j->made[i].z == z ) { return t.numSamples + i; }
    }
    const uint32_t n = 1024 / t.step, v = vertices[k], m = j->numMade++;
    Sample s{ 0, j->stroke, int16_t( v % ( n + 1 ) * t.step ), int16_t( v / ( n + 1 ) * t.step ), z, blend, 0 };
    const uint32_t first = TVFirstVertex( t, v );   // F8: the first sample at v, by the same sort (was a whole-array scan)
    if ( first != UINT32_MAX ) { s.x = t.samples[first].x; s.y = t.samples[first].y; }
    if ( E7HoleCorner( t, v ) ) { s.flags = SAMPLE_PINNED; }
    j->made[m] = s; j->madeVertex[m] = v; return t.numSamples + m;
}
inline Status E7NewSpanId( E7Job* j, uint32_t* id, Diag* d ) {
    if ( uint64_t( j->e->nextSpanId ) + j->numSpanIds + 1 > UINT32_MAX ) {
        return E7Fail( d, CAPACITY, E7Diag( j->e, DIAG_CAPS, uint64_t( j->numSpanIds ) + 1, UINT32_MAX - j->e->nextSpanId ) );
    }
    *id = j->e->nextSpanId + j->numSpanIds++; return OK;
}
inline uint32_t E7Signs( const int32_t a[3], uint32_t* opposing ) {
    uint32_t mask = 0; int first = 0; *opposing = 0;
    for ( uint32_t k = 0; k < 3; ++k ) {
        const int sign = ( a[k] > 0 ) - ( a[k] < 0 ); mask |= a[k] < 0 ? 1u : ( a[k] > 0 ? 4u : 2u );
        if ( sign && !first ) { first = sign; }
        else if ( sign && sign != first && ( mask & 5u ) == 5u ) { *opposing = k; return mask; }
    }
    return mask;
}
inline Status E7Order( E7Job* j, const Span& span, uint32_t si, const int32_t diff[3], Diag* d ) {
    uint32_t bad = 0; const uint32_t sign = E7Signs( diff, &bad );
    if ( ( sign & 5u ) != 5u ) { return OK; }
    uint32_t vertices[3]; TVTriangle( *j->e->t, j->column, j->tri, vertices );
    return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_ORDER, vertices[bad], si, &span ) );
}
inline Status E7Append( E7Job* j, E7Span span, const Span* old, Diag* d ) {
    if ( j->numTarget >= 16 ) { return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_CAPS, j->numTarget + 1, 16 ) ); }
    if ( !old || !E7Same( span, *old ) ) { span.value.generation = j->stroke; j->changed = true; }
    int64_t sum = 0; int32_t maximum = -65536;
    for ( uint32_t k = 0; k < 3; ++k ) {
        const int32_t h = int32_t( E7Sample( *j, span.ref[k + 3] ).z ) - E7Sample( *j, span.ref[k] ).z;
        sum += h; if ( h > maximum ) { maximum = h; }
    }
    uint32_t vertices[3]; TVTriangle( *j->e->t, j->column, j->tri, vertices );
    if ( maximum < 4 ) {
        return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_THIN, vertices[0], j->numTarget, &span.value ) );
    }
    const Sample& a = E7Sample( *j, span.ref[0] ), &b = E7Sample( *j, span.ref[1] ), &c = E7Sample( *j, span.ref[2] );
    const int64_t det = ( int64_t( b.x ) - a.x ) * ( int64_t( c.y ) - a.y ) -
        ( int64_t( b.y ) - a.y ) * ( int64_t( c.x ) - a.x );
    if ( det * sum < 6 ) { return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_THIN, det * sum, 6, &span.value ) ); }
    j->target[j->numTarget++] = span; return OK;
}
inline Status E7CarvePlan( E7Job* j, const int16_t lo[3], const int16_t hi[3], Diag* d ) {
    const Tile& t = *j->e->t; const Column& c = t.cols[j->column];
    // Establish representability for the entire stack before judging thin pieces.
    for ( uint32_t si = 0; si < c.count[j->tri]; ++si ) {
        const Span& old = t.spans[c.first[j->tri] + si]; int32_t hb[3], tl[3], lb[3], th[3];
        bool below = true, above = true;
        for ( uint32_t k = 0; k < 3; ++k ) {
            const int32_t b = t.samples[old.sample[k]].z, top = t.samples[old.sample[k + 3]].z;
            hb[k] = int32_t( hi[k] ) - b; tl[k] = top - lo[k]; lb[k] = int32_t( lo[k] ) - b; th[k] = top - hi[k];
            below = below && hb[k] <= 0; above = above && tl[k] <= 0;
        }
        if ( below || above ) { continue; }
        const int32_t* diff[4] = { hb, tl, lb, th };
        for ( uint32_t q = 0; q < 4; ++q ) { const Status s = E7Order( j, old, si, diff[q], d ); if ( s != OK ) { return s; } }
    }
    for ( uint32_t si = 0; si < c.count[j->tri]; ++si ) {
        const Span& old = t.spans[c.first[j->tri] + si]; int32_t hb[3], tl[3], lb[3], th[3];
        bool below = true, above = true, lower = true, upper = true, lowerNonzero = false, upperNonzero = false;
        for ( uint32_t k = 0; k < 3; ++k ) {
            const int32_t b = t.samples[old.sample[k]].z, top = t.samples[old.sample[k + 3]].z;
            hb[k] = int32_t( hi[k] ) - b; tl[k] = top - lo[k]; lb[k] = int32_t( lo[k] ) - b; th[k] = top - hi[k];
            below = below && hb[k] <= 0; above = above && tl[k] <= 0;
            lower = lower && lb[k] >= 0; upper = upper && th[k] >= 0;
            lowerNonzero = lowerNonzero || lb[k] > 0; upperNonzero = upperNonzero || th[k] > 0;
        }
        if ( below || above ) { const Status s = E7Append( j, E7From( old ), &old, d ); if ( s != OK ) { return s; } continue; }
        lower = lower && lowerNonzero; upper = upper && upperNonzero; j->changed = true;
        if ( lower ) {
            E7Span out = E7From( old ); out.value.flags &= 56u;
            for ( uint32_t k = 0; k < 3; ++k ) { out.ref[k + 3] = E7Boundary( j, k, lo[k], t.samples[old.sample[k + 3]].blend ); }
            const Status s = E7Append( j, out, &old, d ); if ( s != OK ) { return s; }
        }
        if ( upper ) {
            E7Span out = E7From( old ); out.value.flags &= 7u;
            for ( uint32_t k = 0; k < 3; ++k ) { out.ref[k] = E7Boundary( j, k, hi[k], t.samples[old.sample[k]].blend ); }
            if ( lower ) { const Status s = E7NewSpanId( j, &out.value.id, d ); if ( s != OK ) { return s; } }
            const Status s = E7Append( j, out, &old, d ); if ( s != OK ) { return s; }
        }
    }
    return OK;
}
inline Status E7AddPlan( E7Job* j, const int16_t lo[3], const int16_t hi[3], const uint16_t material[3], Diag* d ) {
    const Tile& t = *j->e->t; const Column& c = t.cols[j->column];
    const uint32_t count = c.count[j->tri]; uint32_t begin = count, end = count, gap = 0;
    for ( uint32_t si = 0; si < count; ++si ) {
        const Span& old = t.spans[c.first[j->tri] + si]; int32_t hb[3], tl[3];
        bool below = true, above = true, hbZero = true, tlZero = true, bothPositive = true;
        for ( uint32_t k = 0; k < 3; ++k ) {
            hb[k] = int32_t( hi[k] ) - t.samples[old.sample[k]].z;
            tl[k] = int32_t( t.samples[old.sample[k + 3]].z ) - lo[k];
            below = below && hb[k] <= 0; above = above && tl[k] <= 0;
            hbZero = hbZero && hb[k] == 0; tlZero = tlZero && tl[k] == 0;
            bothPositive = bothPositive && hb[k] >= 0 && tl[k] >= 0;
        }
        if ( below && !hbZero ) { continue; }
        if ( above && !tlZero ) { gap = si + 1; continue; }
        if ( hbZero || tlZero || bothPositive ) { if ( begin == count ) { begin = si; } end = si + 1; continue; }
        Status status = E7Order( j, old, si, hb, d ); if ( status != OK ) { return status; }
        status = E7Order( j, old, si, tl, d ); if ( status != OK ) { return status; }
        return E7Fail( d, NONCONFORMING, E7Diag( j->e, DIAG_ORDER, 0, si, &old ) );
    }
    E7Span added{};
    if ( begin != count ) {
        const Span& lower = t.spans[c.first[j->tri] + begin], &upper = t.spans[c.first[j->tri] + end - 1];
        int32_t bl[3], th[3]; bool newBottom = false, newTop = false;
        for ( uint32_t k = 0; k < 3; ++k ) {
            bl[k] = int32_t( t.samples[lower.sample[k]].z ) - lo[k];
            th[k] = int32_t( t.samples[upper.sample[k + 3]].z ) - hi[k];
            newBottom = newBottom || bl[k] > 0; newTop = newTop || th[k] < 0;
        }
        Status s = E7Order( j, lower, begin, bl, d ); if ( s != OK ) { return s; }
        s = E7Order( j, upper, end - 1, th, d ); if ( s != OK ) { return s; }
        added = E7From( lower ); added.value.material[0] = newTop ? material[0] : upper.material[0];
        added.value.material[1] = newBottom ? material[1] : lower.material[1];
        added.value.material[2] = newTop || newBottom ? material[2] : lower.material[2];
        added.value.flags = uint16_t( ( newBottom ? 0 : lower.flags & 56u ) | ( newTop ? 0 : upper.flags & 7u ) );
        for ( uint32_t k = 0; k < 3; ++k ) {
            added.ref[k] = newBottom ? E7Boundary( j, k, lo[k], 0 ) : lower.sample[k];
            added.ref[k + 3] = newTop ? E7Boundary( j, k, hi[k], 0 ) : upper.sample[k + 3];
        }
        if ( end > begin + 1 ) { added.value.generation = j->stroke; j->changed = true; }
        gap = begin;
    } else {
        const Status s = E7NewSpanId( j, &added.value.id, d ); if ( s != OK ) { return s; }
        for ( uint32_t k = 0; k < 3; ++k ) {
            added.ref[k] = E7Boundary( j, k, lo[k], 0 ); added.ref[k + 3] = E7Boundary( j, k, hi[k], 0 );
            added.value.material[k] = material[k];
        }
    }
    for ( uint32_t si = 0; si <= count; ++si ) {
        if ( si == gap ) {
            const Span* old = begin == count ? nullptr : &t.spans[c.first[j->tri] + begin];
            const Status s = E7Append( j, added, old, d ); if ( s != OK ) { return s; }
        }
        if ( si < count && ( begin == count || si < begin || si >= end ) ) {
            const Span& old = t.spans[c.first[j->tri] + si]; const Status s = E7Append( j, E7From( old ), &old, d );
            if ( s != OK ) { return s; }
        }
    }
    return OK;
}
inline uint32_t E7Replace( const E7Job& j, uint32_t ref ) {
    for ( uint32_t i = 0; i < j.numReplace; ++i ) { if ( ref == j.from[i] ) { return j.to[i]; } }
    return ref;
}
// Output is streamed twice. Pinch's merge carries one span, independent of tile size.
template<class Visit> inline void E7Walk( const E7Job& j, const Visit& visit ) {
    const Tile& t = *j.e->t;
    for ( uint32_t c = 0; c < t.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        if ( j.kind == E7_DETACH && j.removed[c] ) { continue; }
        if ( j.kind == E7_INTERVAL && c == j.column && tr == j.tri ) {
            for ( uint32_t s = 0; s < j.numTarget; ++s ) { visit( c, tr, j.target[s] ); }
            continue;
        }
        E7Span pending{}; bool have = false;
        for ( uint32_t s = 0; s < t.cols[c].count[tr]; ++s ) {
            const Span& old = t.spans[t.cols[c].first[tr] + s]; E7Span out = E7From( old );
            if ( j.kind == E7_PINCH ) {
                for ( uint32_t k = 0; k < 6; ++k ) { out.ref[k] = E7Replace( j, out.ref[k] ); }
                if ( !E7Same( out, old ) ) { out.value.generation = j.stroke; }
                bool merge = have;
                for ( uint32_t k = 0; k < 3; ++k ) { merge = merge && pending.ref[k + 3] == out.ref[k]; }
                if ( merge ) {
                    for ( uint32_t k = 0; k < 3; ++k ) { pending.ref[k + 3] = out.ref[k + 3]; }
                    pending.value.material[0] = out.value.material[0];
                    pending.value.flags = uint16_t( ( pending.value.flags & 56u ) | ( out.value.flags & 7u ) );
                    pending.value.generation = j.stroke; continue;
                }
            }
            if ( have ) { visit( c, tr, pending ); }
            pending = out; have = true;
        }
        if ( have ) { visit( c, tr, pending ); }
    } }
}
inline bool E7SampleLess( const Tile& t, const Sample& a, const Sample& b ) {
    const uint32_t va = TVVertex( t, a ), vb = TVVertex( t, b );
    return va != vb ? va < vb : ( a.z != b.z ? a.z < b.z : a.id < b.id );
}
inline uint32_t E7Find( const Tile& t, const Sample& key ) {
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) { const uint32_t mid = lo + ( hi - lo ) / 2;
        if ( E7SampleLess( t, t.samples[mid], key ) ) { lo = mid + 1; } else { hi = mid; }
    }
    return lo;
}
// F8 (wave 2): bit counts over E7Build's used-sample bitmap (byte i >> 3, bit i & 7, as TVBit), 64 bits a word.
inline uint32_t E7Pop64( uint64_t x ) {
    x = x - ( ( x >> 1 ) & UINT64_C( 0x5555555555555555 ) );
    x = ( x & UINT64_C( 0x3333333333333333 ) ) + ( ( x >> 2 ) & UINT64_C( 0x3333333333333333 ) );
    x = ( x + ( x >> 4 ) ) & UINT64_C( 0x0F0F0F0F0F0F0F0F );
    return uint32_t( ( x * UINT64_C( 0x0101010101010101 ) ) >> 56 );
}
inline uint64_t E7Word( const uint8_t* bits, uint32_t w ) {
    uint64_t v = 0;
    for ( uint32_t q = 0; q < 8; ++q ) { v |= uint64_t( bits[8 * w + q] ) << ( 8 * q ); }
    return v;
}
// Builds the canonical candidate of job j (source: j->e's view) into spans[0, capSpans) and samples[0, capSamples), updates
// j->cols, and returns its view in *candidate and the new-sample count in *newCount. baseSpans/baseSamples only offset the
// CAPACITY diagnostic (records needed and available, counted from the start of the caller's arrays). Validates nothing.
inline Status E7Build( E7Job* j, Span* spans, uint64_t capSpans, Sample* samples, uint64_t capSamples, uint64_t baseSpans,
                       uint64_t baseSamples, Tile* candidateOut, uint32_t* newCountOut, Diag* d ) {
    TileEdit* e = j->e; const Tile& old = *e->t;
    uint8_t used[8192] = {}; bool newUsed[6] = {}; uint32_t ns = 0, nv = 0;
    uint32_t counts[256][2] = {};
    E7Walk( *j, [&]( uint32_t c, uint32_t tr, const E7Span& s ) {
        ++ns; ++counts[c][tr];
        for ( uint32_t k = 0; k < 6; ++k ) {
            if ( s.ref[k] < old.numSamples ) { TVSet( used, s.ref[k] ); }
            else { newUsed[s.ref[k] - old.numSamples] = true; }
        }
    } );
    for ( uint32_t i = 0; i < old.numSamples; ++i ) { if ( TVBit( used, i ) ) { ++nv; } }
    uint32_t newCount = 0;
    for ( uint32_t i = 0; i < j->numMade; ++i ) { if ( newUsed[i] ) { ++nv; ++newCount; } }
    if ( ns > 65535 || ns > capSpans ) {
        return E7Fail( d, CAPACITY, E7Diag( e, DIAG_CAPS, baseSpans + ns, baseSpans + capSpans ) );
    }
    if ( nv > 65535 || nv > capSamples ) {
        return E7Fail( d, CAPACITY, E7Diag( e, DIAG_CAPS, baseSamples + nv, baseSamples + capSamples ) );
    }
    if ( uint64_t( e->nextSampleId ) + newCount > UINT32_MAX ) {
        return E7Fail( d, CAPACITY, E7Diag( e, DIAG_CAPS, newCount, UINT32_MAX - e->nextSampleId ) );
    }
    uint32_t order[6] = {};   // F8: the used made samples by rank, i.e. in (vertex, z) order
    for ( uint32_t i = 0; i < j->numMade; ++i ) { if ( newUsed[i] ) {
        uint32_t rank = 0;
        for ( uint32_t k = 0; k < j->numMade; ++k ) { if ( newUsed[k] &&
            ( j->madeVertex[k] < j->madeVertex[i] || ( j->madeVertex[k] == j->madeVertex[i] && j->made[k].z < j->made[i].z ) ) ) { ++rank; } }
        j->made[i].id = e->nextSampleId + rank; order[rank] = i;
    } }
    if ( j->kind != E7_CANONICAL ) {
        // F8 (wave 2): one linear pass instead of the sort and a binary search a reference. Here the view's samples are
        // sorted by (vertex, z, id) with distinct keys (a validated input, I1, or this function's output) and a made sample's
        // (vertex, z) is free in the view (E7Boundary), so merging the used samples in index order with the used made
        // samples in rank order is the order E7VSort gives, and a sample's place in the merge is what E7Find returns: for an
        // old sample its rank among the used ones plus the made samples before it, for a made sample its rank plus the used
        // samples before it. E7_CANONICAL (an unsorted input, ids cleared for the lookup) keeps the sort below.
        uint32_t below[6] = {}, madeAt[6] = {}, prefix[1025]; uint32_t at = 0, r = 0, usedSoFar = 0; prefix[0] = 0;
        for ( uint32_t i = 0; i < old.numSamples; ++i ) {
            if ( !TVBit( used, i ) ) { continue; }
            while ( r < newCount && E7SampleLess( old, j->made[order[r]], old.samples[i] ) ) {
                below[r] = usedSoFar; madeAt[order[r]] = at; samples[at++] = j->made[order[r]]; ++r;
            }
            Sample s = old.samples[i];
            if ( j->kind == E7_DETACH && j->pin[TVVertex( old, s )] && !( s.flags & SAMPLE_PINNED ) ) {
                s.flags |= SAMPLE_PINNED; s.generation = j->stroke;
            }
            samples[at++] = s; ++usedSoFar;
        }
        while ( r < newCount ) { below[r] = usedSoFar; madeAt[order[r]] = at; samples[at++] = j->made[order[r]]; ++r; }
        const uint32_t words = ( old.numSamples + 63 ) / 64; uint64_t bits[1024];
        for ( uint32_t w = 0; w < words; ++w ) { bits[w] = E7Word( used, w ); prefix[w + 1] = prefix[w] + E7Pop64( bits[w] ); }
        const auto place = [&]( uint32_t ref ) -> uint32_t {
            if ( ref >= old.numSamples ) { return madeAt[ref - old.numSamples]; }
            const uint32_t w = ref >> 6, bit = ref & 63;
            const uint32_t rank = prefix[w] + ( bit ? E7Pop64( bits[w] & ( ( UINT64_C( 1 ) << bit ) - 1 ) ) : 0 );
            uint32_t before = 0; while ( before < newCount && below[before] <= rank ) { ++before; }
            return rank + before;
        };
        Tile candidate = old; candidate.cols = j->cols; candidate.spans = spans; candidate.samples = samples;
        candidate.numSpans = ns; candidate.numSamples = nv;
        at = 0;
        for ( uint32_t c = 0; c < old.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
            j->cols[c].first[tr] = uint16_t( at ); j->cols[c].count[tr] = uint8_t( counts[c][tr] ); at += counts[c][tr];
            if ( counts[c][tr] != old.cols[c].count[tr] ) { j->cols[c].generation = j->stroke; }
        } }
        at = 0;
        E7Walk( *j, [&]( uint32_t, uint32_t, const E7Span& in ) {
            Span s = in.value;
            for ( uint32_t k = 0; k < 6; ++k ) { s.sample[k] = uint16_t( place( in.ref[k] ) ); }
            spans[at++] = s;
        } );
        *candidateOut = candidate; *newCountOut = newCount; return OK;
    }
    uint32_t cursor = 0;
    for ( uint32_t i = 0; i < old.numSamples; ++i ) { if ( TVBit( used, i ) ) {
        Sample s = old.samples[i];
        if ( j->kind == E7_DETACH && j->pin[TVVertex( old, s )] && !( s.flags & SAMPLE_PINNED ) ) {
            s.flags |= SAMPLE_PINNED; s.generation = j->stroke;
        }
        samples[cursor++] = s;
    } }
    for ( uint32_t i = 0; i < j->numMade; ++i ) { if ( newUsed[i] ) { samples[cursor++] = j->made[i]; } }
    E7VSort( E7VArray<Sample>{ reinterpret_cast<unsigned char*>( samples ) }, nv,
        [&]( const Sample& a, const Sample& b ) { return E7SampleLess( old, a, b ); } );
    if ( j->kind == E7_CANONICAL ) {
        // SC2.6 m5 (Revision 3): Canonicalize merges samples at one (vertex, z); the lower id (first in sorted order)
        // survives and references to the others are remapped to it below (lookup by (vertex, z) with id 0).
        uint32_t kept = 0;
        for ( uint32_t i = 0; i < nv; ++i ) {
            if ( kept && samples[kept - 1].z == samples[i].z && TVVertex( old, samples[kept - 1] ) == TVVertex( old, samples[i] ) ) { continue; }
            samples[kept++] = samples[i];
        }
        nv = kept;
    }
    Tile candidate = old; candidate.cols = j->cols; candidate.spans = spans; candidate.samples = samples;
    candidate.numSpans = ns; candidate.numSamples = nv;
    cursor = 0;
    for ( uint32_t c = 0; c < old.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        j->cols[c].first[tr] = uint16_t( cursor ); j->cols[c].count[tr] = uint8_t( counts[c][tr] ); cursor += counts[c][tr];
        if ( j->kind != E7_CANONICAL && counts[c][tr] != old.cols[c].count[tr] ) { j->cols[c].generation = j->stroke; }
    } }
    cursor = 0;
    E7Walk( *j, [&]( uint32_t, uint32_t, const E7Span& in ) {
        Span s = in.value;
        for ( uint32_t k = 0; k < 6; ++k ) {
            Sample key = E7Sample( *j, in.ref[k] ); if ( j->kind == E7_CANONICAL ) { key.id = 0; }
            s.sample[k] = uint16_t( E7Find( candidate, key ) );
        }
        spans[cursor++] = s;
    } );
    if ( j->kind == E7_CANONICAL ) {
        for ( uint32_t c = 0; c < candidate.numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
            Span* range = spans ? spans + j->cols[c].first[tr] : nullptr;
            E7VSort( E7VArray<Span>{ reinterpret_cast<unsigned char*>( range ) }, j->cols[c].count[tr],
                [&]( const Span& a, const Span& b ) {
                    for ( uint32_t k = 0; k < 6; ++k ) { const int16_t za = samples[a.sample[k]].z, zb = samples[b.sample[k]].z;
                        if ( za != zb ) { return za < zb; }
                    }
                    return a.id < b.id;
                } );
        } }
    }
    *candidateOut = candidate; *newCountOut = newCount; return OK;
}
// Copies a validated candidate down into the live records (ascending copy: the candidate lies above them).
inline void E7Commit( TileEdit* e, const Tile& candidate, const Column* cols, uint32_t spanIds, uint32_t sampleIds ) {
    for ( uint32_t i = 0; i < candidate.numSpans; ++i ) { e->spans[i] = candidate.spans[i]; }
    for ( uint32_t i = 0; i < candidate.numSamples; ++i ) { e->samples[i] = candidate.samples[i]; }
    for ( uint32_t i = 0; i < e->t->numCols; ++i ) { e->cols[i] = cols[i]; }
    e->t->numSpans = candidate.numSpans; e->t->numSamples = candidate.numSamples;
    e->nextSpanId += spanIds; e->nextSampleId += sampleIds;
}
inline Status E7Pack( E7Job* j, bool commit, Diag* d ) {
    TileEdit* e = j->e; const Tile& old = *e->t; Tile candidate{}; uint32_t newCount = 0;
    const Status status = E7Build( j, e->spans ? e->spans + old.numSpans : nullptr, uint64_t( e->maxSpans ) - old.numSpans,
        e->samples ? e->samples + old.numSamples : nullptr, uint64_t( e->maxSamples ) - old.numSamples, old.numSpans, old.numSamples,
        &candidate, &newCount, d );
    if ( status != OK ) { return status; }
    Diag first{};
    if ( E7Validate( &candidate, &first ) ) { return E7Fail( d, NONCONFORMING, first ); }
    if ( commit ) { E7Commit( e, candidate, j->cols, j->numSpanIds, newCount ); }
    return OK;
}

// *changed (optional) tells whether the edit changes anything (the drafted approximations' dry runs used it; since rev R
// no caller passes it).
inline Status E7IntervalRun( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             const uint16_t* material, uint32_t stroke, bool commit, Diag* d,
                             bool* changed = nullptr ) {
    if ( changed ) { *changed = false; }
    E7Job job{}; E7Init( &job, e, E7_INTERVAL, stroke ); job.column = column; job.tri = tri;
    if ( !material && lo[0] == hi[0] && lo[1] == hi[1] && lo[2] == hi[2] ) { return OK; }
    const Status s = material ? E7AddPlan( &job, lo, hi, material, d ) : E7CarvePlan( &job, lo, hi, d );
    if ( s != OK ) { return s; }
    if ( !job.changed && job.numTarget == e->cols[column].count[tri] ) { return OK; }
    if ( changed ) { *changed = true; }
    return E7Pack( &job, commit, d );
}
inline Status E7IntervalEntry( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                               const uint16_t* material, bool add, uint32_t stroke, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ||
         !E7OutputInput( d, lo, 3 * sizeof( int16_t ) ) ||
         !E7OutputInput( d, hi, 3 * sizeof( int16_t ) ) ||
         !E7OutputInput( d, material, add ? 3 * sizeof( uint16_t ) : 0 ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    status = E7Target( e, column, tri, stroke, d ); if ( status != OK ) { return status; }
    if ( !lo || !hi || ( add && !material ) ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) ); }
    int16_t a[3], b[3]; uint16_t mats[3] = {}; uint32_t vertices[3]; TVTriangle( *e->t, column, tri, vertices );
    for ( uint32_t k = 0; k < 3; ++k ) {
        a[k] = lo[k]; b[k] = hi[k];
        if ( a[k] > b[k] ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_ORDER, vertices[k], -1 ) ); }
        if ( add ) {
            mats[k] = material[k];
            if ( mats[k] >= e->t->numMaterials ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_MATERIAL, mats[k], e->t->numMaterials ) ); }
        }
    }
    Diag first{}; status = E7IntervalRun( e, column, tri, a, b, add ? mats : nullptr, stroke, true, &first );
    if ( status != OK ) { return E7Fail( d, status, first ); }
    return OK;
}
inline Status E7CarveIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                               uint32_t stroke, Diag* d ) {
    return E7IntervalEntry( e, column, tri, lo, hi, nullptr, false, stroke, d );
}
inline Status E7AddIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             const uint16_t material[3], uint32_t stroke, Diag* d ) {
    return E7IntervalEntry( e, column, tri, lo, hi, material, true, stroke, d );
}
inline Status E7PinchRun( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t mask,
                          uint32_t stroke, bool commit, Diag* d, bool* changed = nullptr ) {
    if ( changed ) { *changed = false; }
    E7Job j{}; E7Init( &j, e, E7_PINCH, stroke ); j.column = column; j.tri = tri;
    const Span& a = e->spans[e->cols[column].first[tri] + span], &b = e->spans[e->cols[column].first[tri] + span + 1];
    // R4: a point pinch (one shared vertex) is legal; the drafted line-pinch-only refusal is struck.
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( ( mask & ( 1u << k ) ) && a.sample[k + 3] != b.sample[k] ) {
            j.from[j.numReplace] = b.sample[k]; j.to[j.numReplace++] = a.sample[k + 3];
        }
    }
    if ( !j.numReplace ) { return OK; }
    if ( changed ) { *changed = true; }
    return E7Pack( &j, commit, d );
}
inline Status E7PinchVerticesEx( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask,
                               uint32_t stroke, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    status = E7Target( e, column, tri, stroke, d ); if ( status != OK ) { return status; }
    if ( !vertexMask || vertexMask > 7 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, vertexMask, 7 ) ); }
    const uint32_t count = e->cols[column].count[tri];
    if ( count < 2 || span >= count - 1 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, span, count ? count - 1 : 0 ) ); }
    Diag first{}; status = E7PinchRun( e, column, tri, span, vertexMask, stroke, true, &first );
    if ( status != OK ) { return E7Fail( d, status, first ); }
    return OK;
}
inline Status E7DetachColumnsEx( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t stroke,
                               Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ||
         !E7OutputInput( d, columns, uint64_t( n ) * sizeof( uint32_t ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    if ( !stroke ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, 0, 1 ) ); }
    if ( !columns && n ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) ); }
    E7Job j{}; E7Init( &j, e, E7_DETACH, stroke ); const uint32_t side = 1024 / e->t->step;
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t c = columns[i];
        if ( c >= e->t->numCols ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, c, e->t->numCols ) ); }
        if ( e->cols[c].flags & COL_HOLE ) { continue; }
        j.removed[c] = true; j.changed = true; j.cols[c].flags = COL_HOLE | COL_DETACHED; j.cols[c].generation = stroke;
        const uint32_t sw = c / side * ( side + 1 ) + c % side;
        j.pin[sw] = j.pin[sw + 1] = j.pin[sw + side + 1] = j.pin[sw + side + 2] = true;
    }
    return j.changed ? E7Pack( &j, true, d ) : OK;
}
inline Status E7CanonicalizeEx( TileEdit* e, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    Diag ignored{};
    if ( E7Validate( e->t, &ignored ) == 0 ) {
        // A valid tile is canonical except, before T2 refuses them (SC2.6 m5), duplicate (vertex, z) samples to merge.
        bool duplicate = false;
        for ( uint32_t i = 1; i < e->t->numSamples && !duplicate; ++i ) {
            const Sample& a = e->samples[i - 1], &b = e->samples[i];
            duplicate = a.z == b.z && TVVertex( *e->t, a ) == TVVertex( *e->t, b );
        }
        if ( !duplicate ) { return OK; }
    }
    E7Job j{}; E7Init( &j, e, E7_CANONICAL, 0 ); return E7Pack( &j, true, d );
}

// ---- CR3-4 batch (2C-3 REVIEW M1). The ops apply in their order to a working copy kept in the arrays' spare tail, whose
// halves are used alternately (each op that changes something reads one half, or the live records, and writes the other);
// no intermediate state is validated; the final state is validated once and copied down. The result is exactly that of
// calling CarveIntervalEx / AddIntervalEx for each op in turn with validation deferred to the end: each op's new samples
// are live in the working copy, so the (vertex, z, strokeId) sharing rule carries across ops, and new ids follow the
// per-op (vertex, z) rank. CAPACITY when an intermediate state does not fit in half the spare tail (callers size the
// spare tail at >= 2x the largest intermediate state and retry larger on CAPACITY; the result never depends on capacity
// beyond success). Column generations are restamped against the input (R9).
struct E7Work { Tile view; TileEdit e; Column cols[256]; };
inline void E7WorkInit( E7Work* w, const TileEdit* e ) {
    w->view = *e->t; for ( uint32_t i = 0; i < e->t->numCols; ++i ) { w->cols[i] = e->cols[i]; }
    w->view.cols = w->cols; w->e = *e; w->e.t = &w->view; w->e.cols = w->cols;
}
inline Status E7BatchStep( E7Work* w, const IntervalOp& op, const int16_t lo[3], const int16_t hi[3], uint32_t stroke,
                           Span* spans, uint64_t capSpans, Sample* samples, uint64_t capSamples, uint64_t baseSpans,
                           uint64_t baseSamples, bool* changed, Diag* d ) {
    *changed = false;
    if ( !op.add && lo[0] == hi[0] && lo[1] == hi[1] && lo[2] == hi[2] ) { return OK; }
    E7Job job{}; E7Init( &job, &w->e, E7_INTERVAL, stroke ); job.column = op.column; job.tri = op.tri;
    Status status = op.add ? E7AddPlan( &job, lo, hi, op.material, d ) : E7CarvePlan( &job, lo, hi, d );
    if ( status != OK ) { return status; }
    if ( !job.changed && job.numTarget == w->cols[op.column].count[op.tri] ) { return OK; }
    Tile candidate{}; uint32_t newCount = 0;
    status = E7Build( &job, spans, capSpans, samples, capSamples, baseSpans, baseSamples, &candidate, &newCount, d );
    if ( status != OK ) { return status; }
    for ( uint32_t i = 0; i < w->view.numCols; ++i ) { w->cols[i] = job.cols[i]; }
    w->view.spans = spans; w->view.samples = samples; w->view.numSpans = candidate.numSpans; w->view.numSamples = candidate.numSamples;
    w->e.spans = spans; w->e.samples = samples; w->e.nextSpanId += job.numSpanIds; w->e.nextSampleId += newCount;
    *changed = true; return OK;
}
// overrideOp < n replaces that op's bounds by (olo, ohi) (the drafted approximations' dry runs; since rev R every caller
// passes UINT32_MAX). The caller validated the input.
inline Status E7BatchRun( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t stroke,
                          uint32_t overrideOp, const int16_t* olo, const int16_t* ohi, bool commit, E7Work* w, Diag* d,
                          bool* changedOut = nullptr ) {
    if ( changedOut ) { *changedOut = false; }
    E7WorkInit( w, e );
    const uint64_t liveSpans = e->t->numSpans, liveSamples = e->t->numSamples;
    const uint64_t spareSpans = uint64_t( e->maxSpans ) - liveSpans, spareSamples = uint64_t( e->maxSamples ) - liveSamples;
    const uint64_t halfSpans = spareSpans / 2, halfSamples = spareSamples / 2;
    Span* regionSpans[2] = { e->spans ? e->spans + liveSpans : nullptr, e->spans ? e->spans + liveSpans + halfSpans : nullptr };
    Sample* regionSamples[2] = { e->samples ? e->samples + liveSamples : nullptr, e->samples ? e->samples + liveSamples + halfSamples : nullptr };
    const uint64_t capSpans[2] = { halfSpans, spareSpans - halfSpans }, capSamples[2] = { halfSamples, spareSamples - halfSamples };
    uint32_t next = 0; bool any = false;
    for ( uint32_t i = 0; i < n; ++i ) {
        const int16_t* lo = i == overrideOp ? olo : ops[i].lo; const int16_t* hi = i == overrideOp ? ohi : ops[i].hi;
        bool changed = false;
        const Status status = E7BatchStep( w, ops[i], lo, hi, stroke, regionSpans[next], capSpans[next], regionSamples[next],
            capSamples[next], liveSpans + ( next ? halfSpans : 0 ), liveSamples + ( next ? halfSamples : 0 ), &changed, d );
        if ( status != OK ) { return status; }
        if ( changed ) { any = true; next ^= 1u; }
    }
    if ( !any ) { return OK; }
    if ( changedOut ) { *changedOut = true; }
    for ( uint32_t c = 0; c < e->t->numCols; ++c ) {
        const Column& a = e->cols[c]; Column& b = w->cols[c];
        const bool differs = a.count[0] != b.count[0] || a.count[1] != b.count[1] || a.flags != b.flags;
        b.generation = differs ? stroke : a.generation;
    }
    // R9 for spans too: a span stamped by some op whose final content equals its input record (same id, sample ids,
    // materials, flags, tags) gets its input generation back (e.g. a carve and an add of the same void in one stroke).
    // F8 (wave 2): the input span with a stamped span's id is looked for in the same (column, tri) list first. Span ids are
    // unique in the validated input, so a hit there is the hit of the whole-array search; an id above every input id has
    // none; otherwise the whole array is searched as before.
    Span* finalSpans = const_cast<Span*>( w->view.spans );
    uint32_t maxId = 0;
    for ( uint32_t k = 0; k < e->t->numSpans; ++k ) { if ( e->spans[k].id > maxId ) { maxId = e->spans[k].id; } }
    for ( uint32_t c = 0; c < e->t->numCols; ++c ) { for ( uint32_t tr = 0; tr < 2; ++tr ) {
        const uint32_t inFirst = e->cols[c].first[tr], inEnd = inFirst + e->cols[c].count[tr];
        const uint32_t outFirst = w->cols[c].first[tr], outEnd = outFirst + w->cols[c].count[tr];
        for ( uint32_t i = outFirst; i < outEnd; ++i ) {
            Span& s = finalSpans[i]; if ( s.generation != stroke || s.id > maxId ) { continue; }
            const Span* found = nullptr;
            for ( uint32_t k = inFirst; k < inEnd && !found; ++k ) { if ( e->spans[k].id == s.id ) { found = &e->spans[k]; } }
            for ( uint32_t k = 0; k < e->t->numSpans && !found; ++k ) { if ( e->spans[k].id == s.id ) { found = &e->spans[k]; } }
            if ( !found ) { continue; }
            const Span& a = *found;
            bool same = a.flags == s.flags && a.lotag == s.lotag && a.hitag == s.hitag;
            for ( uint32_t q = 0; q < 3 && same; ++q ) { same = a.material[q] == s.material[q]; }
            for ( uint32_t q = 0; q < 6 && same; ++q ) { same = e->samples[a.sample[q]].id == w->view.samples[s.sample[q]].id; }
            if ( same ) { s.generation = a.generation; }
        }
    } }
    Diag first{};
    if ( E7Validate( &w->view, &first ) ) { return E7Fail( d, NONCONFORMING, first ); }
    if ( commit ) { E7Commit( e, w->view, w->cols, w->e.nextSpanId - e->nextSpanId, w->e.nextSampleId - e->nextSampleId ); }
    return OK;
}
inline Status E7ApplyIntervalsEx( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t stroke, Diag* d ) {
    if ( !E7OutputSafe( e, d, sizeof( Diag ) ) ||
         !E7OutputInput( d, ops, uint64_t( n ) * sizeof( IntervalOp ) ) ) { return BADINPUT; }
    Status status = E7Structure( e, d ); if ( status != OK ) { return status; }
    status = E7Input( e, d ); if ( status != OK ) { return status; }
    if ( !stroke ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, 0, 1 ) ); }
    if ( !ops && n ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL ) ); }
    for ( uint32_t i = 0; i < n; ++i ) {
        const IntervalOp& op = ops[i];
        if ( op.column >= e->t->numCols ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.column, e->t->numCols ) ); }
        if ( op.tri >= 2 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.tri, 2 ) ); }
        if ( op.add > 1 ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.add, 1 ) ); }
        if ( e->cols[op.column].flags & COL_HOLE ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, op.column, op.tri ) ); }
        if ( i ) {
            const IntervalOp& q = ops[i - 1];
            const bool ascending = q.column != op.column ? q.column < op.column : ( q.tri != op.tri ? q.tri < op.tri : q.span < op.span );
            if ( !ascending ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_CANONICAL, op.column, op.tri ) ); }
        }
        const uint32_t count = e->cols[op.column].count[op.tri];
        if ( op.add ? op.span > count : op.span >= count ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_RANGE, op.span, count ) ); }
        uint32_t vertices[3]; TVTriangle( *e->t, op.column, op.tri, vertices );
        for ( uint32_t k = 0; k < 3; ++k ) {
            if ( op.lo[k] > op.hi[k] ) { return E7Fail( d, BADINPUT, E7Diag( e, DIAG_ORDER, vertices[k], -1 ) ); }
            if ( op.add && op.material[k] >= e->t->numMaterials ) {
                return E7Fail( d, BADINPUT, E7Diag( e, DIAG_MATERIAL, op.material[k], e->t->numMaterials ) );
            }
        }
    }
    E7Work w; Diag first{};
    status = E7BatchRun( e, ops, n, stroke, UINT32_MAX, nullptr, nullptr, true, &w, &first );
    if ( status != OK ) { return E7Fail( d, status, first ); }
    return OK;
}

}}} // namespace exact::terrain::detail
namespace exact { namespace terrain {
// Public forms (director's fix round; rev R; round 2 without p and approx). Ex: the forms with a diagnostic (may be
// null). Every successful return leaves a tile Validate accepts.
inline Status CarveIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                               uint32_t strokeId, Diag* d ) {
    return detail::E7CarveIntervalEx( e, column, tri, lo, hi, strokeId, d );
}
inline Status AddIntervalEx( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             const uint16_t material[3], uint32_t strokeId, Diag* d ) {
    return detail::E7AddIntervalEx( e, column, tri, lo, hi, material, strokeId, d );
}
inline Status PinchVerticesEx( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask,
                               uint32_t strokeId, Diag* d ) {
    return detail::E7PinchVerticesEx( e, column, tri, span, vertexMask, strokeId, d );
}
inline Status PinchVertices( TileEdit* e, uint32_t column, uint32_t tri, uint32_t span, uint32_t vertexMask, uint32_t strokeId, Diag* d ) {
    return PinchVerticesEx( e, column, tri, span, vertexMask, strokeId, d );
}
inline Status DetachColumnsEx( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t strokeId, Diag* d ) {
    return detail::E7DetachColumnsEx( e, columns, n, strokeId, d );
}
inline Status CanonicalizeEx( TileEdit* e, Diag* d ) { return detail::E7CanonicalizeEx( e, d ); }
// CR3-4: one stroke's interval edits on one tile, ops strictly ascending by (column, tri, span); one input and one final
// Validate; atomic.
inline Status ApplyIntervalsEx( TileEdit* e, const IntervalOp* ops, uint32_t n, uint32_t strokeId, Diag* d ) {
    return detail::E7ApplyIntervalsEx( e, ops, n, strokeId, d );
}
inline Status CarveInterval( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                             uint32_t stroke, Diag* d ) {
    return CarveIntervalEx( e, column, tri, lo, hi, stroke, d );
}
inline Status AddInterval( TileEdit* e, uint32_t column, uint32_t tri, const int16_t lo[3], const int16_t hi[3],
                           uint16_t material[3], uint32_t stroke, Diag* d ) {
    return AddIntervalEx( e, column, tri, lo, hi, material, stroke, d );
}
inline Status DetachColumns( TileEdit* e, const uint32_t* columns, uint32_t n, uint32_t stroke ) {
    return DetachColumnsEx( e, columns, n, stroke, nullptr );
}
inline Status Canonicalize( TileEdit* e ) { return CanonicalizeEx( e, nullptr ); }
}}
#endif // EXACT_PART_T7_EDIT_H
