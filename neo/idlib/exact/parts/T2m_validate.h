// M2.11 validation: TC4 I1-I8/I11 only. No clipping or contact predicates.
// TileIndex stores the first caller index for each origin and ID, retaining
// duplicate diagnostics without a whole-map linear search.
#ifndef EXACT_PART_T2M_VALIDATE_H
#define EXACT_PART_T2M_VALIDATE_H
#include <cstdint>
#include <cstddef>
#include "C1_arith.h"
#include "T0_decls.h"
#include "T1_codec.h"

namespace exact { namespace terrain { namespace detail {
inline uint32_t MapHashWord( uint32_t v ) {
    v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; return v ^ ( v >> 16 );
}
inline uint32_t MapOriginHash( int32_t x, int32_t y ) {
    return MapHashWord( uint32_t( x ) ) ^ MapHashWord( uint32_t( y ) + 0x9e3779b9u );
}
inline bool MapIndexMatches( const TileIndex& ix, const Tile* t, uint32_t n ) {
    return ix.tiles == t && ix.count == n && ix.table && ix.cap >= 8 && !( ix.cap & ( ix.cap - 1 ) ) && n <= ix.cap / 8;
}
inline uint32_t MapFindTile( const TileIndex& ix, int64_t x, int64_t y ) {
    if ( !ix.table || ix.cap < 8 || x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX ) { return UINT32_MAX; }
    const uint32_t tileSlots = ix.cap / 4, mask = tileSlots - 1;
    uint32_t slot = MapOriginHash( int32_t( x ), int32_t( y ) ) & mask;
    for ( uint32_t tries = 0; tries < tileSlots; ++tries ) {
        const uint32_t i = ix.table[3 * slot + 2];
        if ( i == UINT32_MAX || i >= ix.count ) { return UINT32_MAX; }
        if ( ix.table[3 * slot] == uint32_t( x ) && ix.table[3 * slot + 1] == uint32_t( y ) ) { return i; }
        slot = ( slot + 1 ) & mask;
    }
    return UINT32_MAX;
}
inline uint32_t MapFindId( const TileIndex& ix, uint32_t id ) {
    if ( !ix.table || ix.cap < 8 ) { return UINT32_MAX; }
    const uint32_t tileSlots = ix.cap / 4, mask = tileSlots - 1;
    uint32_t slot = MapHashWord( id ) & mask;
    for ( uint32_t tries = 0; tries < tileSlots; ++tries ) {
        const uint32_t i = ix.table[3 * tileSlots + slot];
        if ( i == UINT32_MAX || i >= ix.count ) { return UINT32_MAX; }
        if ( ix.tiles[i].tileId == id ) { return i; }
        slot = ( slot + 1 ) & mask;
    }
    return UINT32_MAX;
}
template<class T, class Less> inline void MapSort( T* a, uint32_t n, const Less& less ) {
    const auto sift = [&]( uint32_t start, uint32_t end ) {
        uint32_t node = start;
        while ( node < end / 2 ) {
            uint32_t child = node * 2 + 1;
            if ( child + 1 < end && less( a[child], a[child + 1] ) ) { ++child; }
            if ( !less( a[node], a[child] ) ) { break; }
            const T tmp = a[node]; a[node] = a[child]; a[child] = tmp; node = child;
        }
    };
    for ( uint32_t i = n / 2; i; --i ) { sift( i - 1, n ); }
    for ( uint32_t end = n; end > 1; --end ) {
        const T tmp = a[0]; a[0] = a[end - 1]; a[end - 1] = tmp; sift( 0, end - 1 );
    }
}
// s > 0. C++ division truncates; adjust negative remainders to obtain floor.
inline int32_t I4VertexCoord( int32_t x, int32_t s, int32_t n ) {
    const int32_t shifted = x + s / 2;
    const int32_t rounded = shifted / s - ( shifted % s < 0 ? 1 : 0 );
    return rounded < 0 ? 0 : ( rounded > n ? n : rounded );
}

inline void I4Emit( const Diag& d, Diag* out, uint32_t maxOut, uint32_t* count ) {
    if ( *count < maxOut ) { out[*count] = d; }
    ++*count;
}

// A line-kept boundary with D < s/2 has gaps >= s-2D > 0 and fixed corners,
// hence maps the square boundary homeomorphically. Positive triangle determinants
// give degree +1 inside: no overlapping triangle interiors or fold-over, and the
// resulting piecewise-linear map is an embedding (with I3's single XY per vertex).
// For det > 0, altitude >= h iff det^2 >= h^2*|edge|^2 for every edge.
// In ONE vertex, det is affine and each edge norm convex, so det >= h*|edge|
// defines a convex set; intersections with the cap/line constraints stay convex.
// Joint fields need not be convex: det is bilinear. Always test actual integer
// coordinates below, including empty triangles; no convexity shortcut is used.
// Caller buffers obey T0's pointer/length rules: nonempty arrays are nonnull,
// as is out when maxOut > 0. I3 and span contents are Validate's responsibility.
inline uint32_t CheckI4( const Tile& t, int32_t step, int32_t maxDisplace, Diag* out, uint32_t maxOut ) {
    uint32_t count = 0;
    if ( ( step != 64 && step != 128 && step != 256 ) || step != t.step ) {
        I4Emit( Diag{ DIAG_STEP, t.tileId, 0, 0, 0, step, t.step }, out, maxOut, &count );
        return count;
    }
    const int32_t n = 1024 / step;
    if ( t.numCols != uint32_t( n * n ) ) {
        I4Emit( Diag{ DIAG_CANONICAL, t.tileId, 0, 0, 0, int32_t( t.numCols ), n * n }, out, maxOut, &count );
        return count;
    }
    if ( maxDisplace < 0 || 2 * int64_t( maxDisplace ) >= step ) {
        I4Emit( Diag{ DIAG_DISPLACE, t.tileId, 0, 0, 0, maxDisplace, step / 2 - 1 }, out, maxOut, &count );
        return count;
    }

    struct XY { int32_t x, y; };
    XY vertices[17 * 17];
    bool seen[17 * 17] = {};
    for ( int32_t j = 0; j <= n; ++j ) {
        for ( int32_t i = 0; i <= n; ++i ) {
            vertices[j * ( n + 1 ) + i] = XY{ i * step, j * step };
        }
    }
    for ( uint32_t k = 0; k < t.numSamples; ++k ) {
        const Sample& sample = t.samples[k];
        const int32_t i = I4VertexCoord( sample.x, step, n );
        const int32_t j = I4VertexCoord( sample.y, step, n );
        const int32_t dx = int32_t( sample.x ) - i * step;
        const int32_t dy = int32_t( sample.y ) - j * step;
        const int32_t ax = dx < 0 ? -dx : dx;
        const int32_t ay = dy < 0 ? -dy : dy;
        const int32_t limX = ( i == 0 || i == n ) ? 0 : maxDisplace;
        const int32_t limY = ( j == 0 || j == n ) ? 0 : maxDisplace;
        if ( ax > limX ) {
            I4Emit( Diag{ DIAG_DISPLACE, t.tileId, 0, sample.id, sample.generation, ax, limX }, out, maxOut, &count );
        } else if ( ay > limY ) {
            I4Emit( Diag{ DIAG_DISPLACE, t.tileId, 0, sample.id, sample.generation, ay, limY }, out, maxOut, &count );
        }
        const int32_t v = j * ( n + 1 ) + i;
        if ( !seen[v] ) {
            seen[v] = true;
            vertices[v] = XY{ sample.x, sample.y };
        }
    }

    for ( int32_t j = 0; j < n; ++j ) {
        for ( int32_t i = 0; i < n; ++i ) {
            const uint32_t c = uint32_t( j * n + i );
            const int32_t sw = j * ( n + 1 ) + i;
            const int32_t se = sw + 1, nw = sw + n + 1, ne = nw + 1;
            const bool diagonal = t.cols[c].diagonal != 0;
            const int32_t triVertices[2][3] = {
                { sw, se, diagonal ? nw : ne },
                { diagonal ? se : sw, ne, nw }
            };
            for ( int32_t tri = 0; tri < 2; ++tri ) {
                const XY p[3] = { vertices[triVertices[tri][0]], vertices[triVertices[tri][1]],
                                  vertices[triVertices[tri][2]] };
                const int64_t ux = int64_t( p[1].x ) - p[0].x;
                const int64_t uy = int64_t( p[1].y ) - p[0].y;
                const int64_t vx = int64_t( p[2].x ) - p[0].x;
                const int64_t vy = int64_t( p[2].y ) - p[0].y;
                const int64_t det = ux * vy - uy * vx; // < 2^33 for arbitrary int16 samples.
                bool bad = det <= 0;
                if ( !bad ) {
                    const I128 detSquared = exact::Mul( det, det );
                    for ( int32_t k = 0; k < 3; ++k ) {
                        const int64_t ex = int64_t( p[( k + 1 ) % 3].x ) - p[k].x;
                        const int64_t ey = int64_t( p[( k + 1 ) % 3].y ) - p[k].y;
                        const int64_t edgeSquared = ex * ex + ey * ey;
                        const int64_t h = TERRAIN_MIN_ALTITUDE;
                        if ( exact::Cmp( detSquared, exact::Mul( h * h, edgeSquared ) ) < 0 ) { bad = true; }
                    }
                }
                if ( bad ) {
                    I4Emit( Diag{ DIAG_ORIENT, t.tileId, 0, 0, t.cols[c].generation, int32_t( c ), tri }, out, maxOut, &count );
                }
            }
        }
    }
    return count;
}


inline int32_t TVSat( int64_t x ) { return x < INT32_MIN ? INT32_MIN : ( x > INT32_MAX ? INT32_MAX : int32_t( x ) ); }
inline int64_t TVAbs( int64_t x ) { return x < 0 ? -x : x; }
inline bool TVBit( const uint8_t* p, uint32_t i ) { return ( p[i >> 3] & ( 1u << ( i & 7 ) ) ) != 0; }
inline void TVSet( uint8_t* p, uint32_t i ) { p[i >> 3] |= uint8_t( 1u << ( i & 7 ) ); }
inline void TVClear( uint8_t* p, uint32_t i ) { p[i >> 3] &= uint8_t( ~( 1u << ( i & 7 ) ) ); }
struct TVSink {
    Diag* out; uint32_t cap, count; bool blocked;
    inline void Add( const Diag& d ) {
        if ( count < cap ) { out[count] = d; }
        if ( count != UINT32_MAX ) { ++count; }
        if ( d.code == DIAG_CANONICAL || d.code == DIAG_VERTEX || d.code == DIAG_XY ) { blocked = true; }
    }
};
inline Diag TVDiag( const Tile& t, uint32_t code, int64_t a = 0, int64_t b = 0,
                    const Span* s = nullptr, const Sample* v = nullptr ) {
    return Diag{ code, t.tileId, s ? s->id : 0, v ? v->id : 0,
        v ? v->generation : ( s ? s->generation : 0 ), TVSat( a ), TVSat( b ) };
}
inline uint32_t TVVertex( const Tile& t, const Sample& v ) {
    const int32_t n = 1024 / t.step;
    // Lattice indices <=16; product <=272.
    return uint32_t( I4VertexCoord( v.y, t.step, n ) * ( n + 1 ) + I4VertexCoord( v.x, t.step, n ) );
}
inline void TVTriangle( const Tile& t, uint32_t c, uint32_t tri, uint32_t v[3] ) {
    const uint32_t n = 1024 / t.step, sw = ( c / n ) * ( n + 1 ) + c % n;
    // n<=16, so this lattice-index product is <=272.
    if ( tri == 0 ) { v[0] = sw; v[1] = sw + 1; v[2] = sw + n + 1 + ( t.cols[c].diagonal == 0 ); }
    else { v[0] = sw + ( t.cols[c].diagonal != 0 ); v[1] = sw + n + 2; v[2] = sw + n + 1; }
}
inline bool TVSpanSafe( const Tile& t, const Span& s ) {
    for ( uint32_t k = 0; k < 6; ++k ) { if ( s.sample[k] >= t.numSamples ) { return false; } }
    return true;
}
struct TVId { uint32_t id, index; };
// Sort bounded leaves of an MSD radix tree. Each 32-bit record visits at most
// eight radix levels; an overflowing leaf has >2048 records. Re-reading a leaf
// costs a fixed sixteen-way radix factor, not a records-squared duplicate scan.
template<class Record> inline void TVIdLeaf( const Record* records, uint32_t n, uint32_t prefix,
                                            uint32_t mask, uint8_t* duplicate ) {
    TVId local[2048]; uint32_t used = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( ( records[i].id & mask ) == prefix ) { local[used++] = TVId{ records[i].id, i }; }
    }
    MapSort( local, used, []( const TVId& x, const TVId& y ) {
        return x.id < y.id || ( x.id == y.id && x.index < y.index );
    } );
    for ( uint32_t i = 1; i < used; ++i ) { if ( local[i].id == local[i - 1].id ) { TVSet( duplicate, local[i].index ); } }
}
template<class Record> inline void TVIds( const Record* records, uint32_t n, uint32_t prefix,
                                         uint32_t mask, int shift, uint8_t* duplicate ) {
    uint32_t used = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        if ( ( records[i].id & mask ) == prefix && ++used > 2048 ) { break; }
    }
    if ( used > 2048 && shift >= 0 ) {
        const uint32_t nextMask = mask | ( 15u << shift );
        for ( uint32_t nibble = 0; nibble < 16; ++nibble ) {
            TVIds( records, n, prefix | ( nibble << shift ), nextMask, shift - 4, duplicate );
        }
    } else if ( used > 2048 ) {
        bool first = true;
        for ( uint32_t i = 0; i < n; ++i ) {
            if ( records[i].id != prefix ) { continue; }
            if ( first ) { first = false; } else { TVSet( duplicate, i ); }
        }
    } else if ( used ) { TVIdLeaf( records, n, prefix, mask, duplicate ); }
}

inline bool TVLocal( const Tile* tiles, uint32_t ti, TVSink* sink, const TileIndex& index ) {
    const Tile& t = tiles[ti]; sink->blocked = false;
    if ( t.step != 64 && t.step != 128 && t.step != 256 ) {
        sink->Add( TVDiag( t, DIAG_STEP, t.step, 128 ) ); return false;
    }
    const uint32_t n = 1024 / t.step;
    if ( t.step == 64 ) { sink->Add( TVDiag( t, DIAG_STEP, 64, 128 ) ); }
    // n*n <=256. Storage bounds are checked before dereferencing any array.
    const bool storage = t.numCols == n * n && ( !t.numCols || t.cols ) && ( !t.numSpans || t.spans ) &&
        ( !t.numSamples || t.samples ) && t.numSpans <= 65535 && t.numSamples <= 65535;
    if ( !storage ) { sink->Add( TVDiag( t, DIAG_CANONICAL, t.numCols, n * n ) ); }
    char name[40]; RowName( t.tileId, name );
    if ( !RowEqual( name, t.name ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL ) ); }
    const bool sameId = MapFindId( index, t.tileId ) < ti;
    const bool sameOrigin = MapFindTile( index, t.origin[0], t.origin[1] ) < ti;
    if ( sameId ) { sink->Add( TVDiag( t, DIAG_CANONICAL ) ); }
    if ( sameOrigin ) { sink->Add( TVDiag( t, DIAG_XY ) ); }
    for ( int axis = 0; axis < 3; ++axis ) {
        const int64_t x = t.origin[axis], limit = axis == 2 ? 131072 : 130048;
        if ( axis != 2 && x % 1024 ) { sink->Add( TVDiag( t, DIAG_RANGE, x, 1024 ) ); }
        if ( TVAbs( x ) > limit ) { sink->Add( TVDiag( t, DIAG_RANGE, x, limit ) ); }
    }
    bool badMaterial = t.numMaterials == 0 || t.numMaterials > 255 || !t.materials;
    if ( !badMaterial ) { for ( uint32_t i = 0; i < t.numMaterials; ++i ) {
        if ( !MaterialTokenValid( t.materials[i], MaterialTokenLength( t.materials[i] ) ) ) { badMaterial = true; }
    } }
    if ( badMaterial ) { sink->Add( TVDiag( t, DIAG_MATERIAL, t.numMaterials, 255 ) ); }
    if ( !storage ) { return false; }
    uint8_t referenced[8192] = {}, duplicate[8192] = {};
    for ( uint32_t i = 0; i < t.numSpans; ++i ) { for ( uint32_t k = 0; k < 6; ++k ) {
        const uint32_t v = t.spans[i].sample[k]; if ( v < t.numSamples ) { TVSet( referenced, v ); }
    } }
    TVIds( t.samples, t.numSamples, 0, 0, 28, duplicate );
    uint32_t first[289]; for ( uint32_t i = 0; i < 289; ++i ) { first[i] = UINT32_MAX; }
    uint32_t previous = 0;
    for ( uint32_t i = 0; i < t.numSamples; ++i ) {
        const Sample& v = t.samples[i]; const uint32_t vertex = TVVertex( t, v );
        if ( !v.id || TVBit( duplicate, i ) || ( v.flags & ~SAMPLE_PINNED ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, nullptr, &v ) ); }
        if ( i ) {
            const Sample& prev = t.samples[i - 1];
            // I1 with the 2C-2 review's m5: (vertex index, z) is unique, so sample identity equals sheet coordinates (a
            // stroke's own sample per (vertex, z, strokeId) is merged by Canonicalize, never left as a duplicate).
            if ( vertex < previous || ( vertex == previous && v.z <= prev.z ) ) {
                sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, nullptr, &v ) );
            }
        }
        previous = vertex;
        if ( first[vertex] == UINT32_MAX ) { first[vertex] = i; }
        else { const Sample& a = t.samples[first[vertex]]; if ( a.x != v.x || a.y != v.y ) { sink->Add( TVDiag( t, DIAG_XY, 0, 0, nullptr, &v ) ); } }
        const int32_t coord[3] = { v.x, v.y, v.z };
        for ( int axis = 0; axis < 3; ++axis ) {
            const int64_t value = int64_t( t.origin[axis] ) + coord[axis], limit = axis == 2 ? 262143 : 132096;
            if ( TVAbs( value ) > limit ) { sink->Add( TVDiag( t, DIAG_OVERFLOW, value, limit, nullptr, &v ) ); }
        }
        if ( !TVBit( referenced, i ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, nullptr, &v ) ); }
    }
    for ( uint32_t i = 0; i < 8192; ++i ) { duplicate[i] = 0; }
    TVIds( t.spans, t.numSpans, 0, 0, 28, duplicate );
    for ( uint32_t i = 0; i < t.numSpans; ++i ) {
        const Span& s = t.spans[i];
        if ( !s.id || TVBit( duplicate, i ) || ( s.flags & ~63u ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, &s ) ); }
        if ( !TVSpanSafe( t, s ) ) { sink->Add( TVDiag( t, DIAG_CANONICAL, 0, 0, &s ) ); }
        for ( uint32_t k = 0; k < 3; ++k ) { if ( s.material[k] >= t.numMaterials ) { sink->Add( TVDiag( t, DIAG_MATERIAL, s.material[k], t.numMaterials, &s ) ); } }
    }
    bool columnsBad = false; uint32_t prefix = 0;
    for ( uint32_t ci = 0; ci < t.numCols; ++ci ) {
        const Column& c = t.cols[ci]; const uint32_t before = sink->count;
        const auto columnDiag = [&]( uint32_t code, int64_t a, int64_t b ) {
            Diag d = TVDiag( t, code, a, b ); d.generation = c.generation; sink->Add( d );
        };
        if ( c.diagonal > 1 || ( c.flags & ~3u ) || c.reserved || ( ( c.flags & COL_DETACHED ) && !( c.flags & COL_HOLE ) ) ) {
            columnDiag( DIAG_CANONICAL, ci, 0 );
        }
        for ( uint32_t tri = 0; tri < 2; ++tri ) {
            if ( c.first[tri] != prefix ) { columnDiag( DIAG_CANONICAL, ci, tri ); }
            if ( c.count[tri] > 16 ) { columnDiag( DIAG_CAPS, c.count[tri], 16 ); }
            if ( uint32_t( c.first[tri] ) + c.count[tri] > t.numSpans ) { columnDiag( DIAG_CANONICAL, ci, tri ); }
            prefix += c.count[tri];
        }
        if ( c.flags & COL_HOLE ) {
            if ( c.count[0] || c.count[1] ) { columnDiag( DIAG_CANONICAL, ci, 0 ); }
            const uint32_t sw = ( ci / n ) * ( n + 1 ) + ci % n;
            for ( uint32_t i = 0; i < t.numSamples; ++i ) {
                const uint32_t v = TVVertex( t, t.samples[i] );
                if ( ( v == sw || v == sw + 1 || v == sw + n + 1 || v == sw + n + 2 ) && !( t.samples[i].flags & SAMPLE_PINNED ) ) {
                    sink->Add( TVDiag( t, DIAG_CANONICAL, ci, 0, nullptr, &t.samples[i] ) );
                }
            }
        }
        columnsBad = columnsBad || sink->count != before;
    }
    if ( prefix != t.numSpans ) {
        Diag d = TVDiag( t, DIAG_CANONICAL, n * n - 1, 1 ); d.generation = t.cols[t.numCols - 1].generation;
        sink->Add( d ); columnsBad = true;
    }
    for ( uint32_t ci = 0; ci < t.numCols; ++ci ) { const Column& c = t.cols[ci];
        if ( c.flags & COL_HOLE ) { continue; }
        for ( uint32_t tri = 0; tri < 2; ++tri ) {
            if ( uint32_t( c.first[tri] ) + c.count[tri] > t.numSpans ) { continue; }
            uint32_t vertices[3]; TVTriangle( t, ci, tri, vertices );
            for ( uint32_t si = 0; si < c.count[tri]; ++si ) {
                const Span& s = t.spans[c.first[tri] + si]; if ( !TVSpanSafe( t, s ) ) { continue; }
                const Span* prev = si ? &t.spans[c.first[tri] + si - 1] : nullptr;
                if ( prev && !TVSpanSafe( t, *prev ) ) { prev = nullptr; }
                for ( uint32_t k = 0; k < 3; ++k ) {
                    if ( TVVertex( t, t.samples[s.sample[k]] ) != vertices[k] || TVVertex( t, t.samples[s.sample[k + 3]] ) != vertices[k] ) {
                        sink->Add( TVDiag( t, DIAG_VERTEX, vertices[k], si, &s ) );
                    }
                }
                if ( prev ) {
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const int a = t.samples[s.sample[k]].z, b = t.samples[prev->sample[k]].z;
                        if ( a < b ) { sink->Add( TVDiag( t, DIAG_CANONICAL, ci, tri, &s ) ); break; }
                        if ( a > b ) { break; }
                    }
                }
                int64_t sum = 0, maximum = INT64_MIN;
                for ( uint32_t k = 0; k < 3; ++k ) {
                    const int64_t h = int64_t( t.samples[s.sample[k + 3]].z ) - t.samples[s.sample[k]].z;
                    sum += h; if ( h > maximum ) { maximum = h; }
                    if ( h < 0 ) { sink->Add( TVDiag( t, DIAG_ORDER, vertices[k], si, &s ) ); }
                    else if ( h == 0 && s.sample[k] != s.sample[k + 3] ) { sink->Add( TVDiag( t, DIAG_PINCH, vertices[k], si, &s ) ); }
                }
                if ( maximum < 4 ) { sink->Add( TVDiag( t, DIAG_THIN, vertices[0], si, &s ) ); }
                const Sample& a = t.samples[s.sample[0]], &b = t.samples[s.sample[1]], &v = t.samples[s.sample[2]];
                // Even unvalidated int16 differences are <2^16: det <2^33,
                // sum thickness <2^18 and det*sum <2^51 (valid TC1: <2^47).
                const int64_t det = ( int64_t( b.x ) - a.x ) * ( int64_t( v.y ) - a.y ) -
                    ( int64_t( b.y ) - a.y ) * ( int64_t( v.x ) - a.x );
                const int64_t volume = det * sum;
                if ( volume < 6 ) { sink->Add( TVDiag( t, DIAG_THIN, volume, 6, &s ) ); }
                if ( prev ) {
                    bool merge = true;
                    for ( uint32_t k = 0; k < 3; ++k ) {
                        const int32_t gap = int32_t( t.samples[s.sample[k]].z ) - t.samples[prev->sample[k + 3]].z;
                        if ( gap < 0 ) { sink->Add( TVDiag( t, DIAG_ORDER, vertices[k], si, &s ) ); }
                        else if ( gap == 0 && s.sample[k] != prev->sample[k + 3] ) { sink->Add( TVDiag( t, DIAG_PINCH, vertices[k], si, &s ) ); }
                        merge = merge && gap == 0 && s.sample[k] == prev->sample[k + 3];
                    }
                    if ( merge ) { sink->Add( TVDiag( t, DIAG_MERGE, vertices[0], si, &s ) ); }
                }

            }
        }
    }
    if ( t.step != 64 && !columnsBad ) {
        const uint32_t remain = sink->count < sink->cap ? sink->cap - sink->count : 0;
        const uint32_t count = CheckI4( t, t.step, TerrainMaxDisplace( t.step ), remain ? sink->out + sink->count : nullptr, remain );
        sink->count = count > UINT32_MAX - sink->count ? UINT32_MAX : sink->count + count;
    }
    return t.step != 64 && !columnsBad && !sink->blocked;
}

inline uint32_t TVFirstVertex( const Tile& t, uint32_t vertex ) {
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) { const uint32_t m = lo + ( hi - lo ) / 2; if ( TVVertex( t, t.samples[m] ) < vertex ) { lo = m + 1; } else { hi = m; } }
    return lo < t.numSamples && TVVertex( t, t.samples[lo] ) == vertex ? lo : UINT32_MAX;
}
inline int64_t TVCoord( const Tile& t, uint32_t vertex, int axis ) {
    const uint32_t n = 1024 / t.step;
    // Lattice index <=16 and step<=256, product <=1024.
    return int64_t( t.origin[axis] ) + ( axis == 0 ? vertex % ( n + 1 ) : vertex / ( n + 1 ) ) * t.step;
}
// Map-level XY checks include corners, since I3 covers every holding tile.
// FoldTile itself needs only the four edge neighbours. Neighbour sample access
// is range checked independently so malformed maps cannot escape validation.
inline bool TVBorderStorage( const Tile& t ) {
    return ( t.step == 128 || t.step == 256 ) && t.numSamples <= 65535 && ( !t.numSamples || t.samples );
}
inline void TVMapRules( const Tile* tiles, const TileIndex& ix, uint32_t i, TVSink* sink ) {
    const Tile& b = tiles[i]; const uint32_t bn = 1024 / b.step;
    uint32_t candidates[8], count = 0;
    for ( int32_t dy = -1; dy <= 1; ++dy ) { for ( int32_t dx = -1; dx <= 1; ++dx ) {
        if ( !dx && !dy ) { continue; }
        const uint32_t j = MapFindTile( ix, int64_t( b.origin[0] ) + 1024 * dx, int64_t( b.origin[1] ) + 1024 * dy );
        if ( j < i ) { candidates[count++] = j; }
    } }
    MapSort( candidates, count, []( uint32_t a, uint32_t bb ) { return a < bb; } );
    for ( uint32_t ci = 0; ci < count; ++ci ) {
        const Tile& a = tiles[candidates[ci]];
        if ( !TVBorderStorage( a ) ) { continue; }
        const uint32_t an = 1024 / a.step;
        for ( uint32_t vi = 0; vi < b.numSamples; ++vi ) {
            const Sample& v = b.samples[vi]; const uint32_t bv = TVVertex( b, v ), x = bv % ( bn + 1 ), y = bv / ( bn + 1 );
            if ( x != 0 && x != bn && y != 0 && y != bn ) { continue; }
            const int64_t dx = TVCoord( b, bv, 0 ) - a.origin[0], dy = TVCoord( b, bv, 1 ) - a.origin[1];
            if ( dx < 0 || dx > 1024 || dy < 0 || dy > 1024 || dx % a.step || dy % a.step ) { continue; }
            if ( dx != 0 && dx != 1024 && dy != 0 && dy != 1024 ) { continue; }
            const uint32_t av = uint32_t( dy / a.step ) * ( an + 1 ) + uint32_t( dx / a.step );
            const uint32_t ai = TVFirstVertex( a, av ); if ( ai == UINT32_MAX ) { continue; }
            const Sample& u = a.samples[ai];
            if ( int64_t( a.origin[0] ) + u.x != int64_t( b.origin[0] ) + v.x || int64_t( a.origin[1] ) + u.y != int64_t( b.origin[1] ) + v.y ) {
                sink->Add( TVDiag( b, DIAG_XY, 0, 0, nullptr, &v ) );
            }
        }
        const int64_t dx = TVAbs( int64_t( a.origin[0] ) - b.origin[0] ), dy = TVAbs( int64_t( a.origin[1] ) - b.origin[1] );
        if ( ( ( dx == 1024 && dy == 0 ) || ( dx == 0 && dy == 1024 ) ) && a.step != b.step ) {
            sink->Add( TVDiag( b, DIAG_STEP, b.step, a.step ) );
        }
    }
}
}}}
namespace exact { namespace terrain {
inline Status BuildTileIndex( const Tile* t, uint32_t n, uint32_t* table, uint32_t cap, TileIndex* out ) {
    if ( !out || ( !t && n ) || !table || cap < 8 || ( cap & ( cap - 1 ) ) ) { return BADINPUT; }
    if ( n > cap / 8 ) { return CAPACITY; }
    const uint32_t tileSlots = cap / 4, mask = tileSlots - 1;
    for ( uint32_t i = 0; i < cap; ++i ) { table[i] = UINT32_MAX; }
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t x = uint32_t( t[i].origin[0] ), y = uint32_t( t[i].origin[1] );
        uint32_t slot = detail::MapOriginHash( t[i].origin[0], t[i].origin[1] ) & mask;
        while ( table[3 * slot + 2] != UINT32_MAX ) {
            if ( table[3 * slot] == x && table[3 * slot + 1] == y ) { break; }
            slot = ( slot + 1 ) & mask;
        }
        if ( table[3 * slot + 2] == UINT32_MAX ) { table[3 * slot] = x; table[3 * slot + 1] = y; table[3 * slot + 2] = i; }
        slot = detail::MapHashWord( t[i].tileId ) & mask;
        while ( table[3 * tileSlots + slot] != UINT32_MAX && t[table[3 * tileSlots + slot]].tileId != t[i].tileId ) { slot = ( slot + 1 ) & mask; }
        if ( table[3 * tileSlots + slot] == UINT32_MAX ) { table[3 * tileSlots + slot] = i; }
    }
    *out = TileIndex{ t, n, table, cap }; return OK;
}
inline uint32_t ValidateTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, Diag* out, uint32_t maxOut ) {
    if ( !t || i >= n || ( !out && maxOut ) || !detail::MapIndexMatches( ix, t, n ) ) {
        if ( out && maxOut ) { out[0] = Diag{ DIAG_CANONICAL, 0, 0, 0, 0, 0, 0 }; } return 1;
    }
    detail::TVSink sink{ out, maxOut, 0, false };
    if ( detail::TVLocal( t, i, &sink, ix ) ) { detail::TVMapRules( t, ix, i, &sink ); }
    return sink.count;
}
inline uint32_t Validate( const Tile* t, uint32_t n, const FoldParams& p, Diag* out, uint32_t maxOut ) {
    if ( ( !t && n ) || ( !out && maxOut ) || p.xsplit > 1 || n > 4096 ) {
        if ( out && maxOut ) { out[0] = Diag{ n > 4096 ? DIAG_CAPS : DIAG_CANONICAL, 0, 0, 0, 0, 0, 0 }; } return 1;
    }
    uint32_t table[32768]; TileIndex ix{};
    if ( BuildTileIndex( t, n, table, 32768, &ix ) != OK ) { return 1; }
    uint32_t count = 0;
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t remain = count < maxOut ? maxOut - count : 0;
        const uint32_t found = ValidateTile( t, n, ix, i, remain ? out + count : nullptr, remain );
        count = found > UINT32_MAX - count ? UINT32_MAX : count + found;
    }
    return count;
}
}}
#endif // EXACT_PART_T2M_VALIDATE_H
