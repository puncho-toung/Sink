// M2.11: raw prisms, opposite-edge coverage, ordered whole-map emission.
#ifndef EXACT_PART_T3M_FOLDMAP_H
#define EXACT_PART_T3M_FOLDMAP_H
#include <cstdint>
#include <cstddef>
#include "C1_arith.h"
#include "C2_triple.h"
#include "T0_decls.h"
#include "T1_codec.h"
#include "T2m_validate.h"
#include "XSplit.h"

namespace exact { namespace terrain {
// Entries are first-emission indices. The caller owns both arrays; cap is a power
// of two and should be >=2*max. A full table returns CAPACITY, never loops forever.
struct PlaneTable { Plane* planes; uint32_t count, max; uint32_t* hashSlots; uint32_t cap; };
namespace detail {
inline bool MKeyEqual( const Plane& a, const Plane& b ) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}
inline uint32_t MKeyHash( const Plane& p ) {
    // Only bucket placement uses modulo-2^64 arithmetic; output order is unaffected.
    uint64_t h = UINT64_C(1469598103934665603);
    const int64_t v[4] = { p.a, p.b, p.c, p.d };
    for ( uint32_t k = 0; k < 4; ++k ) {
        uint64_t x = uint64_t( v[k] ); x ^= x >> 30; x *= UINT64_C(0xbf58476d1ce4e5b9);
        x ^= x >> 27; x *= UINT64_C(0x94d049bb133111eb); h ^= x ^ ( x >> 31 );
        h *= UINT64_C(1099511628211);
    }
    return uint32_t( h ^ ( h >> 32 ) );
}
inline uint32_t MPow2( uint64_t need ) {
    uint32_t n = 1;
    while ( n < need && n < ( UINT32_C(1) << 31 ) ) { n <<= 1; }
    return n < need ? 0 : n;
}
struct MArena {
    unsigned char* data; size_t bytes;
    template<class T> T* Take( size_t n ) {
        const uintptr_t p = reinterpret_cast<uintptr_t>( data );
        const size_t pad = size_t( ( 0 - p ) & ( alignof( T ) - 1 ) );
        if ( n > SIZE_MAX / sizeof( T ) || pad > bytes || n * sizeof( T ) > bytes - pad ) { return nullptr; }
        T* result = reinterpret_cast<T*>( data + pad );
        data += pad + n * sizeof( T ); bytes -= pad + n * sizeof( T ); return result;
    }
};
inline void MReset( FoldOut* out ) {
    if ( out ) { out->numPlanes = out->numSides = out->numBrushes = out->numTiles = 0;
                 out->xFaces = out->xCrossings = out->xAccepted = out->xSkipped = out->xPieces = 0; }
}
inline bool MOutValid( const FoldOut* out ) {
    return out && ( out->maxPlanes == 0 || out->planes ) && ( out->maxSides == 0 || out->sides ) &&
        ( out->maxBrushes == 0 || out->brushes );
}
struct MCache { uint32_t side[2]; };
struct MPrism { Plane key[5]; Point point[6]; int8_t orient[5]; uint8_t present; };
inline Status MBuildPrism( const Tile& tile, const Span& span, MPrism* prism ) {
    prism->present = 3;
    for ( uint32_t k = 0; k < 6; ++k ) {
        const Sample& sample = tile.samples[span.sample[k]];
        prism->point[k] = Point{ int64_t( tile.origin[0] ) + sample.x, int64_t( tile.origin[1] ) + sample.y,
            int64_t( tile.origin[2] ) + sample.z };
    }
    for ( uint32_t role = 0; role < 5; ++role ) {
        int orient = 0; Status status = OK;
        if ( role < 2 ) {
            const uint32_t base = role == ROLE_TOP ? 3 : 0;
            status = PlaneFromPoints( prism->point[base], prism->point[base + 1], prism->point[base + 2], &prism->key[role], &orient );
            orient = role == ROLE_TOP ? 1 : -1;
        } else {
            const uint32_t k = role - ROLE_SIDE0, j = ( k + 1 ) % 3;
            const Point* point = prism->point;
            if ( point[k].z == point[k + 3].z && point[j].z == point[j + 3].z ) { continue; }
            const int64_t a = point[j].y - point[k].y, b = point[k].x - point[j].x;
            status = exact::detail::CanonPlane( exact::detail::FromI64( a ), exact::detail::FromI64( b ),
                exact::detail::FromI64( 0 ), exact::detail::FromI64( a * point[k].x + b * point[k].y ), &prism->key[role], &orient );
            prism->present |= uint8_t( 1u << role );
        }
        if ( status != OK ) { return status; } prism->orient[role] = int8_t( orient );
    }
    return OK;
}
// The opposite triangle is determined by lattice topology, never by a search of
// all map spans. Only its column and two samples per cap of its spans are read.
struct MOpposite { uint32_t tile, column, tri, a, b; };
inline MOpposite MOppositeEdge( const Tile* tiles, const TileIndex& ix, uint32_t ti,
                               uint32_t column, uint32_t tri, uint32_t edge, const uint32_t v[3] ) {
    const Tile& tile = tiles[ti]; const int32_t n = 1024 / tile.step;
    const uint32_t va = v[edge], vb = v[( edge + 1 ) % 3], vc = v[( edge + 2 ) % 3];
    int32_t ax = int32_t( va % uint32_t( n + 1 ) ), ay = int32_t( va / uint32_t( n + 1 ) );
    int32_t bx = int32_t( vb % uint32_t( n + 1 ) ), by = int32_t( vb / uint32_t( n + 1 ) );
    int32_t cx = int32_t( column % uint32_t( n ) ), cy = int32_t( column / uint32_t( n ) );
    uint32_t oi = ti;
    if ( ax != bx && ay != by ) { /* The opposite triangle remains in this column. */ }
    else if ( ay == by ) { cx = ax < bx ? ax : bx; cy = ay - ( int32_t( vc / uint32_t( n + 1 ) ) > ay ); }
    else { cx = ax - ( int32_t( vc % uint32_t( n + 1 ) ) > ax ); cy = ay < by ? ay : by; }
    int32_t dx = 0, dy = 0;
    if ( cx < 0 ) { dx = -1; } else if ( cx >= n ) { dx = 1; }
    if ( cy < 0 ) { dy = -1; } else if ( cy >= n ) { dy = 1; }
    if ( dx || dy ) {
        oi = MapFindTile( ix, int64_t( tile.origin[0] ) + dx * 1024, int64_t( tile.origin[1] ) + dy * 1024 );
        if ( oi == UINT32_MAX ) { return MOpposite{ UINT32_MAX, 0, 0, 0, 0 }; }
        cx -= dx * n; cy -= dy * n; ax -= dx * n; bx -= dx * n; ay -= dy * n; by -= dy * n;
    }
    const uint32_t oc = uint32_t( cy * n + cx );
    const uint32_t a = uint32_t( ay * ( n + 1 ) + ax ), b = uint32_t( by * ( n + 1 ) + bx );
    for ( uint32_t ot = 0; ot < 2; ++ot ) {
        if ( oi == ti && oc == column && ot == tri ) { continue; }
        uint32_t ov[3]; TVTriangle( tiles[oi], oc, ot, ov );
        uint32_t ia = 3, ib = 3;
        for ( uint32_t k = 0; k < 3; ++k ) { if ( ov[k] == a ) { ia = k; } if ( ov[k] == b ) { ib = k; } }
        if ( ia < 3 && ib < 3 ) { return MOpposite{ oi, oc, ot, ia, ib }; }
    }
    return MOpposite{ UINT32_MAX, 0, 0, 0, 0 };
}
inline void MLine( const Tile& tile, const Span& s, uint32_t a, uint32_t b, uint32_t cap, int64_t z[2] ) {
    z[0] = int64_t( tile.origin[2] ) + tile.samples[s.sample[a + cap * 3]].z;
    z[1] = int64_t( tile.origin[2] ) + tile.samples[s.sample[b + cap * 3]].z;
}
inline bool MContains( const int64_t lo[2], const int64_t hi[2], const int64_t bottom[2], const int64_t top[2] ) {
    return lo[0] <= bottom[0] && lo[1] <= bottom[1] && hi[0] >= top[0] && hi[1] >= top[1];
}
inline bool MCovered( const Tile* tiles, const MOpposite& opposite, const int64_t bottom[2], const int64_t top[2] ) {
    if ( opposite.tile == UINT32_MAX ) { return false; }
    const Tile& t = tiles[opposite.tile]; const Column& c = t.cols[opposite.column];
    int64_t lo[2] = {}, hi[2] = {}; bool active = false;
    for ( uint32_t k = 0; k < c.count[opposite.tri]; ++k ) {
        const Span& s = t.spans[c.first[opposite.tri] + k]; int64_t b[2], h[2];
        MLine( t, s, opposite.a, opposite.b, 0, b ); MLine( t, s, opposite.a, opposite.b, 1, h );
        // Under I5 a nonidentical gap is positive throughout the open edge. A
        // positive-area affine side cannot cross it while remaining covered.
        if ( active && ( b[0] != hi[0] || b[1] != hi[1] ) ) {
            if ( MContains( lo, hi, bottom, top ) ) { return true; } active = false;
        }
        if ( !active ) { lo[0] = b[0]; lo[1] = b[1]; active = true; }
        hi[0] = h[0]; hi[1] = h[1];
    }
    return active && MContains( lo, hi, bottom, top );
}
// WP2.10: MCovered over the part [ta, tb] of the face (t = p / q from the face's vertex k to k + 1, q > 0): every line
// is affine, so a merged band that holds the side's bottom and top at both ends holds it over the part. Two opposite
// spans merge where the lower one's top and the upper one's bottom are equal at both ends (then on the whole part).
// Values are scaled by each end's q: |z| < 2^18, q < 2^26, so every product stays below 2^45.
inline int64_t MAt( const int64_t z[2], int64_t p, int64_t q ) { return z[0] * q + ( z[1] - z[0] ) * p; }
inline bool MCoveredPart( const Tile* tiles, const MOpposite& opposite, const int64_t bottom[2], const int64_t top[2],
                          int64_t pa, int64_t qa, int64_t pb, int64_t qb ) {
    if ( opposite.tile == UINT32_MAX ) { return false; }
    const Tile& t = tiles[opposite.tile]; const Column& c = t.cols[opposite.column];
    const int64_t want[2][2] = { { MAt( bottom, pa, qa ), MAt( bottom, pb, qb ) }, { MAt( top, pa, qa ), MAt( top, pb, qb ) } };
    int64_t lo[2] = {}, hi[2] = {}; bool active = false;
    for ( uint32_t k = 0; k < c.count[opposite.tri]; ++k ) {
        const Span& s = t.spans[c.first[opposite.tri] + k]; int64_t b[2], h[2];
        MLine( t, s, opposite.a, opposite.b, 0, b ); MLine( t, s, opposite.a, opposite.b, 1, h );
        const int64_t bs[2] = { MAt( b, pa, qa ), MAt( b, pb, qb ) }, hs[2] = { MAt( h, pa, qa ), MAt( h, pb, qb ) };
        if ( active && ( bs[0] != hi[0] || bs[1] != hi[1] ) ) {
            if ( lo[0] <= want[0][0] && lo[1] <= want[0][1] && hi[0] >= want[1][0] && hi[1] >= want[1][1] ) { return true; }
            active = false;
        }
        if ( !active ) { lo[0] = bs[0]; lo[1] = bs[1]; active = true; }
        hi[0] = hs[0]; hi[1] = hs[1];
    }
    return active && lo[0] <= want[0][0] && lo[1] <= want[0][1] && hi[0] >= want[1][0] && hi[1] >= want[1][1];
}
// The position of a piece vertex on the lattice edge k of in, as t = *p / *q from vx[k], vy[k] (q > 0).
inline void MEdgeT( const XTriIn& in, uint32_t k, const XPoint& v, int64_t* p, int64_t* q ) {
    const uint32_t j = ( k + 1 ) % 3; const int64_t dx = in.vx[j] - in.vx[k], dy = in.vy[j] - in.vy[k];
    if ( dx != 0 ) { *p = v.x - in.vx[k] * v.w; *q = dx * v.w; } else { *p = v.y - in.vy[k] * v.w; *q = dy * v.w; }
    if ( *q < 0 ) { *p = -*p; *q = -*q; }
}
inline bool MTileLess( const Tile* t, uint32_t a, uint32_t b ) {
    return t[a].origin[1] < t[b].origin[1] || ( t[a].origin[1] == t[b].origin[1] && t[a].origin[0] < t[b].origin[0] );
}
inline void MSortTiles( const Tile* t, uint32_t* order, uint32_t n ) {
    for ( uint32_t i = 0; i < n; ++i ) { order[i] = i; }
    // n<=4096; insertion order is already sorted for the usual row-major map.
    for ( uint32_t i = 1; i < n; ++i ) {
        const uint32_t item = order[i]; uint32_t j = i;
        while ( j && MTileLess( t, item, order[j - 1] ) ) { order[j] = order[j - 1]; --j; } order[j] = item;
    }
}
} // namespace detail

inline Status InitPlaneTable( PlaneTable* table ) {
    if ( !table || !table->hashSlots || !table->cap || ( table->cap & ( table->cap - 1 ) ) ||
         ( table->max && !table->planes ) ) { return BADINPUT; }
    table->count = 0; for ( uint32_t i = 0; i < table->cap; ++i ) { table->hashSlots[i] = UINT32_MAX; } return OK;
}
inline Status InternPlane( PlaneTable* table, const Plane& key, uint32_t* index ) {
    if ( !table || !index || !table->hashSlots || !table->cap || ( table->cap & ( table->cap - 1 ) ) ||
         table->count > table->max || ( table->max && !table->planes ) ) { return BADINPUT; }
    uint32_t slot = detail::MKeyHash( key ) & ( table->cap - 1 );
    for ( uint32_t probes = 0; probes < table->cap; ++probes ) {
        const uint32_t old = table->hashSlots[slot];
        if ( old == UINT32_MAX ) {
            if ( table->count == table->max ) { return CAPACITY; }
            *index = table->count++; table->planes[*index] = key; table->hashSlots[slot] = *index; return OK;
        }
        if ( old >= table->count ) { return BADINPUT; }
        if ( detail::MKeyEqual( table->planes[old], key ) ) { *index = old; return OK; }
        slot = ( slot + 1 ) & ( table->cap - 1 );
    }
    return CAPACITY;
}

inline size_t FoldTileScratchBytes( const Tile& t ) {
    const uint64_t keys = uint64_t( t.numSpans ) * 5; const uint32_t cap = detail::MPow2( keys * 2 + 1 );
    if ( !cap || keys > SIZE_MAX / sizeof( detail::MCache ) ) { return SIZE_MAX; }
    const uint64_t bytes = uint64_t( cap ) * sizeof( uint32_t ) + keys * sizeof( detail::MCache ) + 16;
    return bytes > SIZE_MAX ? SIZE_MAX : size_t( bytes );
}
inline size_t FoldTileScratchBytesX( const Tile& t, uint32_t maxPieces, uint32_t maxKeys ) {
    const uint64_t base = uint64_t( t.numSpans ) * 5, keys = maxKeys > base ? maxKeys : base;
    const uint32_t cap = detail::MPow2( keys * 2 + 1 );
    if ( !cap || keys > SIZE_MAX / sizeof( detail::MCache ) ) { return SIZE_MAX; }
    const uint64_t bytes = uint64_t( cap ) * sizeof( uint32_t ) + keys * sizeof( detail::MCache ) + 16 +
        sizeof( detail::XScratch ) + 16 + uint64_t( maxPieces ) * sizeof( detail::XPiece ) + 16;
    return bytes > SIZE_MAX ? SIZE_MAX : size_t( bytes );
}
// Requires successful validation of the immutable map and matching index. This
// avoids repeating validation inside every worker. All counts reset on failure.
inline Status FoldTile( const Tile* t, uint32_t n, const TileIndex& ix, uint32_t i, const FoldParams& p,
                        void* scratch, size_t bytes, FoldOut* out, Diag* d, uint32_t maxD, uint32_t* numD ) {
    detail::MReset( out ); if ( numD ) { *numD = 0; }
    if ( !numD || !t || i >= n || !detail::MapIndexMatches( ix, t, n ) || p.xsplit > 1 ||
         ( maxD && !d ) || !detail::MOutValid( out ) || !scratch ) { return BADINPUT; }
    const Tile& tile = t[i]; const size_t need = p.xsplit ? FoldTileScratchBytesX( tile, 1, out->maxPlanes ) : FoldTileScratchBytes( tile );
    if ( need == SIZE_MAX || bytes < need ) { return CAPACITY; }
    if ( tile.numSpans > UINT32_MAX / 5 ) { return CAPACITY; }
    const uint32_t keys = p.xsplit && out->maxPlanes > tile.numSpans * 5 ? out->maxPlanes : tile.numSpans * 5;
    const uint32_t cap = detail::MPow2( uint64_t( keys ) * 2 + 1 );
    detail::MArena arena{ static_cast<unsigned char*>( scratch ), bytes };
    uint32_t* hashSlots = arena.Take<uint32_t>( cap ); detail::MCache* cache = arena.Take<detail::MCache>( keys );
    if ( !hashSlots || !cache ) { return CAPACITY; }
    // WP2.10: the X-split's scratch, then as many pieces as the rest holds (one triangle's at a time)
    detail::XScratch* xscratch = p.xsplit ? arena.Take<detail::XScratch>( 1 ) : nullptr;
    if ( p.xsplit && !xscratch ) { return CAPACITY; }
    const uint32_t maxPieces = p.xsplit ? uint32_t( arena.bytes / sizeof( detail::XPiece ) > UINT32_MAX ? UINT32_MAX :
                                                     arena.bytes / sizeof( detail::XPiece ) ) : 0;
    detail::XPiece* pieces = maxPieces ? arena.Take<detail::XPiece>( maxPieces ) : nullptr;
    if ( p.xsplit && !pieces ) { return CAPACITY; }
    PlaneTable table{ out->planes, 0, out->maxPlanes, hashSlots, cap }; InitPlaneTable( &table );
    for ( uint32_t k = 0; k < keys; ++k ) { cache[k].side[0] = cache[k].side[1] = UINT32_MAX; }
    if ( table.max > keys ) { table.max = keys; }   // the triple cache holds `keys` planes; more is CAPACITY
    const auto failure = [&]( Status status, const Span* s ) {
        detail::MReset( out );
        if ( status != CAPACITY && s ) {
            *numD = 1; if ( maxD ) { d[0] = Diag{ status == OUT_OF_RANGE ? DIAG_OVERFLOW : DIAG_CANONICAL,
                tile.tileId, s->id, 0, s->generation, 0, 0 }; }
        }
        return status;
    };
    for ( uint32_t c = 0; c < tile.numCols; ++c ) { for ( uint32_t tri = 0; tri < 2; ++tri ) {
        const Column& column = tile.cols[c]; if ( !column.count[tri] ) { continue; }
        uint32_t v[3]; detail::TVTriangle( tile, c, tri, v ); detail::MOpposite opposite[3];
        for ( uint32_t k = 0; k < 3; ++k ) { opposite[k] = detail::MOppositeEdge( t, ix, i, c, tri, k, v ); }
        detail::MPrism prisms[TERRAIN_MAX_SPANS_PER_TRI];
        for ( uint32_t sidx = 0; sidx < column.count[tri]; ++sidx ) {
            const Span& s = tile.spans[column.first[tri] + sidx];
            const Status status = detail::MBuildPrism( tile, s, &prisms[sidx] );
            if ( status != OK ) { return failure( status, &s ); }
        }
        // X-split hook, once per triangle: all raw prisms exist, classification
        // has not started. Input is v[3], prisms' bottom/top vertex heights, and
        // each opposite[k]'s bottom/top lines at its endpoint indices a,b.
        // Neighbour lines are gathered by MLine; no third vertex is needed.
        if ( p.xsplit ) {
            // WP2.10: the triangle's spans and its three faces' opposite lines (in this triangle's k -> k + 1 order)
            const uint32_t count = column.count[tri];
            int32_t bot[TERRAIN_MAX_SPANS_PER_TRI][3], top[TERRAIN_MAX_SPANS_PER_TRI][3];
            Plane capKey[2 * TERRAIN_MAX_SPANS_PER_TRI]; int8_t capOrient[2 * TERRAIN_MAX_SPANS_PER_TRI];
            detail::XLine other[3][2 * TERRAIN_MAX_SPANS_PER_TRI];
            detail::XTriIn in{};
            for ( uint32_t k = 0; k < 3; ++k ) { in.vx[k] = prisms[0].point[k].x; in.vy[k] = prisms[0].point[k].y; }
            for ( uint32_t sidx = 0; sidx < count; ++sidx ) {
                for ( uint32_t k = 0; k < 3; ++k ) { bot[sidx][k] = int32_t( prisms[sidx].point[k].z ); top[sidx][k] = int32_t( prisms[sidx].point[k + 3].z ); }
                capKey[2 * sidx] = prisms[sidx].key[ROLE_TOP]; capOrient[2 * sidx] = 1;
                capKey[2 * sidx + 1] = prisms[sidx].key[ROLE_BOTTOM]; capOrient[2 * sidx + 1] = -1;
            }
            in.numSpans = count; in.bot = bot; in.top = top; in.capKey = capKey; in.capOrient = capOrient;
            for ( uint32_t k = 0; k < 3; ++k ) {
                in.numOther[k] = 0; in.other[k] = other[k];
                if ( opposite[k].tile == UINT32_MAX ) { continue; }
                const Tile& ot = t[opposite[k].tile]; const Column& oc = ot.cols[opposite[k].column];
                for ( uint32_t q = 0; q < oc.count[opposite[k].tri]; ++q ) {
                    const Span& os = ot.spans[oc.first[opposite[k].tri] + q]; int64_t z[2];
                    for ( uint32_t which = 0; which < 2; ++which ) {
                        detail::MLine( ot, os, opposite[k].a, opposite[k].b, which, z );
                        other[k][in.numOther[k]++] = detail::XLine{ int32_t( z[0] ), int32_t( z[1] ) };
                    }
                }
            }
            uint32_t numPieces = 0; detail::XStats stats{};
            const Status xs = detail::XSplitTriangle( in, xscratch, pieces, maxPieces, &numPieces, &stats );
            if ( xs == CAPACITY ) { return failure( CAPACITY, nullptr ); }
            if ( xs != OK ) { return failure( xs, &tile.spans[column.first[tri]] ); }
            out->xFaces += stats.activeFaces; out->xCrossings += stats.crossings; out->xAccepted += stats.accepted;
            out->xSkipped += stats.skipped;
            if ( stats.activeFaces ) {
                out->xPieces += numPieces;
                uint32_t pi = 0;
                for ( uint32_t sidx = 0; sidx < count; ++sidx ) {
                    const Span& s = tile.spans[column.first[tri] + sidx]; const detail::MPrism& prism = prisms[sidx];
                    for ( uint16_t rank = 0; pi < numPieces && pieces[pi].span == sidx; ++pi, ++rank ) {
                        const detail::XPiece& piece = pieces[pi];
                        if ( out->numBrushes == out->maxBrushes ) { return failure( CAPACITY, nullptr ); }
                        FoldBrush brush{}; brush.firstSide = out->numSides; brush.tile = tile.tileId; brush.spanId = s.id;
                        brush.generation = s.generation; brush.column = uint16_t( c ); brush.tri = uint8_t( tri ); brush.piece = rank;
                        for ( uint32_t q = 0; q < piece.numSides; ++q ) {
                            const detail::XSide& xside = piece.side[q];
                            FoldSide side{}; side.role = uint8_t( xside.role );
                            if ( xside.role < 2 ) { side.material = s.material[xside.role]; }
                            else if ( xside.role == ROLE_INTERNAL ) { side.flags = FSF_BURIED; side.material = MAT_CAULK; }
                            else {
                                const uint32_t k = uint32_t( xside.role ) - ROLE_SIDE0, j = ( k + 1 ) % 3;
                                uint32_t e = 0; while ( e < 2 && piece.latticeFace[e] != int32_t( k ) ) { ++e; }
                                int64_t pa, qa, pb, qb;
                                detail::MEdgeT( in, k, piece.vertex[e], &pa, &qa ); detail::MEdgeT( in, k, piece.vertex[( e + 1 ) % 3], &pb, &qb );
                                const int64_t bottom[2] = { prism.point[k].z, prism.point[j].z }, ztop[2] = { prism.point[k + 3].z, prism.point[j + 3].z };
                                side.flags = detail::MCoveredPart( t, opposite[k], bottom, ztop, pa, qa, pb, qb ) ? FSF_BURIED : 0;
                                side.material = side.flags ? MAT_CAULK : s.material[2];
                            }
                            if ( out->numSides == out->maxSides ) { return failure( CAPACITY, nullptr ); }
                            Status status = InternPlane( &table, xside.key, &side.plane ); if ( status != OK ) { return failure( status, &s ); }
                            if ( side.plane >= keys ) { return failure( CAPACITY, nullptr ); }
                            side.orient = int8_t( xside.orient ); const uint32_t orientation = xside.orient > 0 ? 1 : 0;
                            const uint32_t old = cache[side.plane].side[orientation];
                            if ( old != UINT32_MAX ) { side.triple = out->sides[old].triple; }
                            else {
                                status = CanonicalTriple( xside.key, xside.orient, &side.triple ); if ( status != OK ) { return failure( status, &s ); }
                                cache[side.plane].side[orientation] = out->numSides;
                            }
                            out->sides[out->numSides++] = side;
                        }
                        brush.numSides = out->numSides - brush.firstSide; out->brushes[out->numBrushes++] = brush;
                    }
                }
                continue;
            }
        }
        for ( uint32_t sidx = 0; sidx < column.count[tri]; ++sidx ) {
            const Span& s = tile.spans[column.first[tri] + sidx]; const detail::MPrism& prism = prisms[sidx];
            const Point* point = prism.point;
            if ( out->numBrushes == out->maxBrushes ) { return failure( CAPACITY, &s ); }
            FoldBrush brush{}; brush.firstSide = out->numSides; brush.tile = tile.tileId; brush.spanId = s.id; brush.generation = s.generation;
            brush.column = uint16_t( c ); brush.tri = uint8_t( tri );
            for ( uint32_t role = 0; role < 5; ++role ) {
                if ( !( prism.present & ( 1u << role ) ) ) { continue; }
                const Plane& key = prism.key[role]; const int orient = prism.orient[role];
                Status status = OK; FoldSide side{}; side.role = uint8_t( role );
                if ( role < 2 ) { side.material = s.material[role]; }
                else {
                    const uint32_t k = role - ROLE_SIDE0, j = ( k + 1 ) % 3;
                    const int64_t bottom[2] = { point[k].z, point[j].z }, top[2] = { point[k + 3].z, point[j + 3].z };
                    side.flags = detail::MCovered( t, opposite[k], bottom, top ) ? FSF_BURIED : 0;
                    side.material = side.flags ? MAT_CAULK : s.material[2];
                }
                if ( out->numSides == out->maxSides ) { return failure( CAPACITY, &s ); }
                status = InternPlane( &table, key, &side.plane ); if ( status != OK ) { return failure( status, &s ); }
                side.orient = int8_t( orient ); const uint32_t orientation = orient > 0 ? 1 : 0;
                const uint32_t old = cache[side.plane].side[orientation];
                if ( old != UINT32_MAX ) { side.triple = out->sides[old].triple; }
                else {
                    status = CanonicalTriple( key, orient, &side.triple ); if ( status != OK ) { return failure( status, &s ); }
                    cache[side.plane].side[orientation] = out->numSides;
                }
                out->sides[out->numSides++] = side;
            }
            brush.numSides = out->numSides - brush.firstSide; out->brushes[out->numBrushes++] = brush;
        }
    } }
    out->numPlanes = table.count; out->numTiles = n; return OK;
}

// CR3-7: the fold's own prism rule (MBuildPrism), so the editor's live count and the fold share one emission rule.
inline uint32_t SpanPlaneKeys( const Tile& t, uint32_t span, Plane out[5] ) {
    if ( !out || span >= t.numSpans || !t.spans || !t.samples || ( t.numCols && !t.cols ) ) { return UINT32_MAX; }
    for ( uint32_t c = 0; c < t.numCols; ++c ) { for ( uint32_t tri = 0; tri < 2; ++tri ) {
        const Column& col = t.cols[c];
        if ( span < col.first[tri] || span >= uint32_t( col.first[tri] ) + col.count[tri] ) { continue; }
        if ( col.flags & COL_HOLE ) { return 0; }
        if ( !detail::TVSpanSafe( t, t.spans[span] ) ) { return UINT32_MAX; }
        detail::MPrism prism{};
        if ( detail::MBuildPrism( t, t.spans[span], &prism ) != OK ) { return UINT32_MAX; }
        uint32_t n = 0;
        for ( uint32_t role = 0; role < 5; ++role ) { if ( prism.present & ( 1u << role ) ) { out[n++] = prism.key[role]; } }
        return n;
    } }
    return 0;
}

// hashSlots must already describe out->planes[0..numPlanes), initially all UINT32_MAX.
// Appending is in caller order. On failure counts and hash entries are rolled back.
inline Status AppendFoldTile( const FoldOut& tile, FoldOut* out, uint32_t* hashSlots, uint32_t cap ) {
    if ( &tile == out || !detail::MOutValid( &tile ) || tile.numPlanes > tile.maxPlanes ||
         tile.numSides > tile.maxSides || tile.numBrushes > tile.maxBrushes || ( tile.numBrushes && !tile.numTiles ) ||
         !detail::MOutValid( out ) || !hashSlots || !cap || ( cap & ( cap - 1 ) ) || out->numSides > out->maxSides ||
         out->numBrushes > out->maxBrushes || out->numPlanes > out->maxPlanes ||
         ( out->numTiles && out->numTiles != tile.numTiles ) ) { return BADINPUT; }
    if ( tile.numSides > out->maxSides - out->numSides || tile.numBrushes > out->maxBrushes - out->numBrushes ) { return CAPACITY; }
    const uint32_t oldPlanes = out->numPlanes, oldSides = out->numSides, oldBrushes = out->numBrushes;
    PlaneTable table{ out->planes, out->numPlanes, out->maxPlanes, hashSlots, cap };
    for ( uint32_t k = 0; k < tile.numSides; ++k ) {
        FoldSide side = tile.sides[k]; Status status = side.plane >= tile.numPlanes ? BADINPUT : InternPlane( &table, tile.planes[side.plane], &side.plane );
        if ( status != OK ) {
            for ( uint32_t j = 0; j < cap; ++j ) { if ( hashSlots[j] >= oldPlanes ) { hashSlots[j] = UINT32_MAX; } }
            out->numSides = oldSides; return status;
        }
        out->sides[out->numSides++] = side;
    }
    for ( uint32_t k = 0; k < tile.numBrushes; ++k ) {
        FoldBrush brush = tile.brushes[k]; brush.firstSide += oldSides; out->brushes[oldBrushes + k] = brush;
    }
    out->numBrushes += tile.numBrushes; out->numPlanes = table.count; out->numTiles = tile.numTiles;
    out->xFaces += tile.xFaces; out->xCrossings += tile.xCrossings; out->xAccepted += tile.xAccepted;
    out->xSkipped += tile.xSkipped; out->xPieces += tile.xPieces; return OK;
}

inline size_t FoldScratchBytes( const Tile* t, uint32_t n ) {
    if ( ( n && !t ) || n > 4096 ) { return SIZE_MAX; }
    uint64_t spans = 0; uint32_t largest = 0; size_t local = 16;
    for ( uint32_t i = 0; i < n; ++i ) {
        spans += t[i].numSpans; if ( t[i].numSpans > largest ) { largest = t[i].numSpans; }
        const size_t s = FoldTileScratchBytes( t[i] ); if ( s == SIZE_MAX ) { return SIZE_MAX; } if ( s > local ) { local = s; }
    }
    const uint32_t hash = detail::MPow2( spans * 10 + 1 ), index = detail::MPow2( uint64_t( n ) * 8 + 8 );
    if ( !hash || !index ) { return SIZE_MAX; }
    const uint64_t bytes = uint64_t( hash + uint64_t( index ) + n ) * sizeof( uint32_t ) +
        uint64_t( largest ) * 5 * sizeof( Plane ) + local + 64;
    return bytes > SIZE_MAX ? SIZE_MAX : size_t( bytes );
}
inline Status Fold( const Tile* t, uint32_t n, const FoldParams& p, void* scratch, size_t bytes, FoldOut* out,
                    Diag* d, uint32_t maxD, uint32_t* numD ) {
    detail::MReset( out ); if ( numD ) { *numD = 0; }
    if ( !numD || ( n && !t ) || n > 4096 || p.xsplit != 0 || ( maxD && !d ) || !detail::MOutValid( out ) || !scratch ) { return BADINPUT; }
    const size_t need = FoldScratchBytes( t, n ); if ( need == SIZE_MAX || bytes < need ) { return CAPACITY; }
    uint64_t spans = 0; uint32_t largest = 0;
    for ( uint32_t i = 0; i < n; ++i ) { spans += t[i].numSpans; if ( t[i].numSpans > largest ) { largest = t[i].numSpans; } }
    const uint32_t hc = detail::MPow2( spans * 10 + 1 ), ic = detail::MPow2( uint64_t( n ) * 8 + 8 );
    detail::MArena arena{ static_cast<unsigned char*>( scratch ), bytes };
    uint32_t* index = arena.Take<uint32_t>( ic ); uint32_t* order = arena.Take<uint32_t>( n );
    uint32_t* hash = arena.Take<uint32_t>( hc ); Plane* planes = arena.Take<Plane>( size_t( largest ) * 5 );
    if ( !index || !order || !hash || !planes ) { return CAPACITY; }
    TileIndex ix{}; Status status = BuildTileIndex( t, n, index, ic, &ix ); if ( status != OK ) { return status; }
    for ( uint32_t i = 0; i < n; ++i ) {
        const uint32_t written = *numD < maxD ? *numD : maxD;
        const uint32_t count = ValidateTile( t, n, ix, i, maxD > written ? d + written : nullptr, maxD - written );
        *numD = count > UINT32_MAX - *numD ? UINT32_MAX : *numD + count;
    }
    if ( *numD ) { return BADINPUT; }
    detail::MSortTiles( t, order, n );
    for ( uint32_t k = 0; k < hc; ++k ) { hash[k] = UINT32_MAX; }
    for ( uint32_t k = 0; k < n; ++k ) {
        const uint32_t oldSides = out->numSides, oldBrushes = out->numBrushes;
        FoldOut local{ planes, 0, largest * 5, out->sides ? out->sides + oldSides : nullptr, 0, out->maxSides - oldSides,
            out->brushes ? out->brushes + oldBrushes : nullptr, 0, out->maxBrushes - oldBrushes, 0, 0, 0, 0, 0, 0 };
        status = FoldTile( t, n, ix, order[k], p, arena.data, arena.bytes, &local, d, maxD, numD );
        if ( status == OK ) { status = AppendFoldTile( local, out, hash, hc ); }
        if ( status != OK ) { detail::MReset( out ); return status; }
    }
    out->numTiles = n; return OK;
}

namespace detail {
struct FText {
    char* data; uint64_t used;
    inline void Char( char ch ) { if ( data ) { data[used] = ch; } ++used; }
    inline void String( const char* text ) { while ( *text ) { Char( *text++ ); } }
    inline void Number( int64_t value ) {
        if ( value < 0 ) { Char( '-' ); }
        uint64_t magnitude = exact::detail::AbsU64( value ); char digits[20]; uint32_t count = 0;
        do { digits[count++] = char( '0' + magnitude % 10 ); magnitude /= 10; } while ( magnitude );
        while ( count ) { Char( digits[--count] ); }
    }
};
inline uint64_t FWrite( const FoldOut& f, const Tile* tiles, char* buf ) {
    FText text{ buf, 0 }; const Tile* materialTile = nullptr;
    for ( uint32_t b = 0; b < f.numBrushes; ++b ) {
        const FoldBrush& brush = f.brushes[b];
        if ( !materialTile || materialTile->tileId != brush.tile ) {
            materialTile = nullptr;
            for ( uint32_t i = 0; i < f.numTiles; ++i ) {
                if ( tiles[i].tileId == brush.tile ) { materialTile = &tiles[i]; break; }
            }
            if ( !materialTile ) { return UINT64_MAX; }
        }
        text.String( "{\n" );
        for ( uint32_t k = 0; k < brush.numSides; ++k ) {
            const FoldSide& side = f.sides[brush.firstSide + k];
            for ( uint32_t v = 0; v < 3; ++v ) {
                if ( v ) { text.Char( ' ' ); } text.String( "( " ); text.Number( side.triple.p[v].x ); text.Char( ' ' );
                text.Number( side.triple.p[v].y ); text.Char( ' ' ); text.Number( side.triple.p[v].z ); text.String( " )" );
            }
            text.Char( ' ' );
            if ( side.flags & FSF_BURIED ) { text.String( "common/caulk" ); }
            else {
                const char* token = materialTile->materials[side.material]; const uint32_t length = MaterialTokenLength( token );
                for ( uint32_t j = 0; j < length; ++j ) { text.Char( token[j] ); }
            }
            const Plane& p = f.planes[side.plane];
            const uint64_t a = exact::detail::AbsU64( p.a ), bb = exact::detail::AbsU64( p.b ), c = exact::detail::AbsU64( p.c );
            text.String( c >= a && c >= bb ? " [ 1 0 0 0 ] [ 0 -1 0 0 ]" :
                         a >= bb ? " [ 0 1 0 0 ] [ 0 0 -1 0 ]" : " [ 1 0 0 0 ] [ 0 0 -1 0 ]" );
            text.String( " 0 1 1\n" );
        }
        text.String( "}\n" );
    }
    return text.used;
}
} // namespace detail
inline uint32_t WriteBrushText( const FoldOut& f, const Tile* t, char* buf, uint32_t cap ) {
    const uint64_t size = detail::FWrite( f, t, nullptr );
    // The uint32 API cannot represent longer text; no partial text is written.
    if ( size > UINT32_MAX ) { return UINT32_MAX; }
    if ( size <= cap && buf ) { detail::FWrite( f, t, buf ); if ( size < cap ) { buf[size] = '\0'; } }
    return uint32_t( size );
}
}} // namespace exact::terrain
#endif // EXACT_PART_T3M_FOLDMAP_H
