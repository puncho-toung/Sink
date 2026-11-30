// The S4.2 terrain mapping core of Phase 2C stage 2C-4b, vendored byte for byte below this comment from
// plans/map-graph/phase2c/stages/2C-4/replan/astra-2/terrain_map_core.h, so the standalone checks beside it
// (check_map.cpp, ref_map.py) judge this very code; dress_terrain.cpp is its only caller in dmap and gives it
// compact copies of the fold's tiles (TC3: column, span, sample) in (origin Y, origin X) order.
#ifndef TERRAIN_MAP_CORE_H
#define TERRAIN_MAP_CORE_H

#include <vector>
#include <algorithm>
#include <unordered_map>
#include <cstdint>
#include <cmath>

// Standalone TC3 views, not serialized TC3 records. Coordinates passed to queries
// are map-frame 1/32 units, strictly between -2^23 and +2^23.
// dmap snap adds <=0.5 grid step per axis; its weld adds <=1 more. Thus
// XY error <=1.5*sqrt(2)<3 and 3D error <=1.5*sqrt(3)<3 grid steps.
// Use 3 for XY containment, crease line distance and projection extension;
// keep the plane tolerance at 4. Equality passes. Crease buckets have a
// conservative 6-step XY halo (3 perpendicular + 3 along the segment).
// Valid sample edges: |dx|,|dy| <= 320 < 2^9, |dz| <= 65535 < 2^16
// in whole units. Exact whole-unit normals have |nx|,|ny| < 2^26,
// |nz| < 2^19; n.n < 2^54. Query differences < 2^24; n.q < 2^52.
// A plane-dot L1 guard bounds the value before squaring: |dot| < 2^30,
// so dot^2 < 2^60 and 16*n.n < 2^58 fit int64. XY edges in grid
// units are < 2^14; edge functions < 2^39. The analogous XY guard
// bounds negative edge functions before squaring (3*(10240+10240)<2^16).
// The conservative XY bounding-box margin numerator is < 2^33.
// Blend weights total < 2^41, weighted sum < 2^49, half-up numerator
// < 2^51, including a query far from its supplied cap.
// Crease d has XY < 2^14, Z < 2^21; d.d < 2^43, q.d < 2^47,
// cross(q,d) components < 2^46. L1 guards reduce cross/projection
// values below 2^24 before squaring; three squares < 2^50.
// All distance and blend predicates are exact int64. Only normal
// normalization/cosine uses double. With IEEE binary64, nearest rounding,
// no fast-math and -ffp-contract=off, fixed evaluation order is reproducible
// on the tested toolchain; no cross-libm/architecture bit-identity claim.

namespace terrainmap {

struct Column { uint16_t first[2]; uint8_t count[2]; uint8_t diagonal; uint8_t flags; };
struct Span { uint16_t sample[6]; uint16_t flags; };
struct Sample { int16_t x, y, z; uint8_t blend; };
struct Tile {
    int32_t origin[3]; uint16_t step;
    const Column* cols; uint32_t numCols;
    const Span* spans; uint32_t numSpans;
    const Sample* samples; uint32_t numSamples;
};
// span is the absolute index in Tile::spans. Canonical order differs from
// member layout: (tile, column, tri, span, role). role 0 TOP, 1 BOTTOM.
struct CapRef { uint32_t tile, column; uint16_t span; uint8_t tri, role; };
struct Segment { int64_t a[3], b[3]; };
class Index;
inline bool FindCap( const Index&, const int64_t[3], const float[3], CapRef* );
inline uint8_t BlendAt( const Index&, const CapRef&, const int64_t[3] );
inline uint32_t NumCreaseSegments( const Index& );
inline const Segment& CreaseSegment( const Index&, uint32_t );
inline bool EdgeOnCrease( const Index&, const int64_t[3], const int64_t[3] );

namespace detail {
inline int64_t Abs( int64_t x ) { return x < 0 ? -x : x; }
inline int64_t FloorDiv( int64_t x, int64_t d ) { return x / d - ( x % d < 0 ); }
inline bool InRange( const int64_t p[3] ) {
    for ( int k = 0; k < 3; ++k ) {
        if ( p[k] <= -( int64_t( 1 ) << 23 ) || p[k] >= ( int64_t( 1 ) << 23 ) ) { return false; }
    }
    return true;
}
inline uint64_t Key( int64_t x, int64_t y ) {
    return ( uint64_t( uint32_t( x ) ) << 32 ) | uint32_t( y );
}
inline int64_t Orient( const int64_t a[3], const int64_t b[3], const int64_t p[3] ) {
    return ( b[0] - a[0] ) * ( p[1] - a[1] ) - ( b[1] - a[1] ) * ( p[0] - a[0] );
}
inline void Point( const Tile& t, uint16_t sample, int64_t p[3] ) {
    const Sample& s = t.samples[sample];
    p[0] = ( int64_t( t.origin[0] ) + s.x ) * 32;
    p[1] = ( int64_t( t.origin[1] ) + s.y ) * 32;
    p[2] = ( int64_t( t.origin[2] ) + s.z ) * 32;
}
inline void Corners( uint32_t n, uint32_t column, uint8_t diagonal, uint8_t tri, uint32_t v[3] ) {
    const uint32_t sw = column / n * ( n + 1 ) + column % n;
    const uint32_t se = sw + 1, nw = sw + n + 1, ne = nw + 1;
    if ( diagonal == 0 ) {
        v[0] = sw; v[1] = tri == 0 ? se : ne; v[2] = tri == 0 ? ne : nw;
    } else {
        v[0] = tri == 0 ? sw : se; v[1] = tri == 0 ? se : ne; v[2] = nw;
    }
}
inline bool PointLess( const int64_t a[3], const int64_t b[3] ) {
    for ( int k = 0; k < 3; ++k ) { if ( a[k] != b[k] ) { return a[k] < b[k]; } }
    return false;
}
inline bool SegmentLess( const Segment& a, const Segment& b ) {
    if ( PointLess( a.a, b.a ) ) { return true; }
    if ( PointLess( b.a, a.a ) ) { return false; }
    return PointLess( a.b, b.b );
}
inline bool SegmentEqual( const Segment& a, const Segment& b ) {
    for ( int k = 0; k < 3; ++k ) { if ( a.a[k] != b.a[k] || a.b[k] != b.b[k] ) { return false; } }
    return true;
}

struct Cap {
    CapRef ref;
    int32_t xy[3][2];
    int32_t low[2], high[2]; // conservative bounds on the tolerated triangle
    int64_t z, n[3], n2, planeGuard;
    double unit[3];
};
inline bool Accept( const Cap& c, const int64_t p[3], const double f[3] ) {
    if ( c.n[2] == 0 || p[0] < c.low[0] || p[0] > c.high[0] ||
         p[1] < c.low[1] || p[1] > c.high[1] ) { return false; }
    const double dot = ( c.unit[0] * f[0] + c.unit[1] * f[1] ) + c.unit[2] * f[2];
    if ( dot < 0.9999 ) { return false; }
    const int64_t pd = c.n[0] * ( p[0] - c.xy[0][0] ) +
                       c.n[1] * ( p[1] - c.xy[0][1] ) + c.n[2] * ( p[2] - c.z );
    if ( Abs( pd ) > c.planeGuard || pd * pd > 16 * c.n2 ) { return false; }
    for ( int k = 0; k < 3; ++k ) {
        const int j = ( k + 1 ) % 3;
        const int64_t dx = int64_t( c.xy[j][0] ) - c.xy[k][0];
        const int64_t dy = int64_t( c.xy[j][1] ) - c.xy[k][1];
        const int64_t side = dx * ( p[1] - c.xy[k][1] ) - dy * ( p[0] - c.xy[k][0] );
        if ( side < 0 && ( -side > 3 * ( Abs( dx ) + Abs( dy ) ) ||
                          side * side > 9 * ( dx * dx + dy * dy ) ) ) { return false; }
    }
    return true;
}
inline bool OnSegment( const Segment& s, const int64_t p[3] ) {
    int64_t d[3], q[3], cross[3];
    int64_t length2 = 0, projection = 0, l1 = 0;
    for ( int k = 0; k < 3; ++k ) {
        d[k] = s.b[k] - s.a[k]; q[k] = p[k] - s.a[k];
        length2 += d[k] * d[k]; projection += q[k] * d[k]; l1 += Abs( d[k] );
    }
    if ( length2 == 0 ) { return q[0] * q[0] + q[1] * q[1] + q[2] * q[2] <= 9; }
    const int64_t excess = projection < 0 ? -projection : projection > length2 ? projection - length2 : 0;
    if ( excess > 3 * l1 || excess * excess > 9 * length2 ) { return false; }
    cross[0] = q[1] * d[2] - q[2] * d[1];
    cross[1] = q[2] * d[0] - q[0] * d[2];
    cross[2] = q[0] * d[1] - q[1] * d[0];
    for ( int k = 0; k < 3; ++k ) { if ( Abs( cross[k] ) > 3 * l1 ) { return false; } }
    return cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2] <= 9 * length2;
}
} // namespace detail

class Index {
public:
    // Copies descriptors, borrows immutable arrays until the next Build/destruction.
    // Input order must be nondecreasing (origin Y, origin X); equal XY is allowed.
    // On invalid input returns false and leaves an empty usable index. Allocation
    // failure uses the standard allocator exception. Zero-area caps are retained
    // for BlendAt/crease extraction but never match FindCap.
    bool Build( const Tile* tiles, uint32_t numTiles ) {
        tiles_.clear(); next_.clear(); heads_.clear(); offsets_.clear(); first_.clear(); caps_.clear();
        segments_.clear(); buckets_.clear();
        if ( numTiles > 4096 || ( numTiles != 0 && tiles == nullptr ) ) { return false; }
        for ( uint32_t ti = 0; ti < numTiles; ++ti ) {
            const Tile& t = tiles[ti];
            if ( ( t.step != 128 && t.step != 256 ) || detail::Abs( t.origin[0] ) > 130048 ||
                 detail::Abs( t.origin[1] ) > 130048 || detail::Abs( t.origin[2] ) > 131072 ||
                 t.origin[0] % 1024 != 0 || t.origin[1] % 1024 != 0 ||
                 t.numCols != uint32_t( 1024 / t.step ) * ( 1024 / t.step ) ||
                 t.numSpans > 65536 || t.numSamples > 65536 || t.cols == nullptr ||
                 ( t.numSpans != 0 && t.spans == nullptr ) || ( t.numSamples != 0 && t.samples == nullptr ) ) { return false; }
            if ( ti != 0 && ( t.origin[1] < tiles[ti - 1].origin[1] ||
                 ( t.origin[1] == tiles[ti - 1].origin[1] && t.origin[0] < tiles[ti - 1].origin[0] ) ) ) { return false; }
            const uint32_t n = 1024 / t.step;
            for ( uint32_t ci = 0; ci < t.numCols; ++ci ) {
                const Column& col = t.cols[ci];
                if ( col.diagonal > 1 || ( ( col.flags & 3 ) && ( col.count[0] || col.count[1] ) ) ) { return false; }
                for ( uint8_t tr = 0; tr < 2; ++tr ) {
                    if ( col.count[tr] > 16 || ( col.count[tr] != 0 &&
                         uint32_t( col.first[tr] ) + col.count[tr] > t.numSpans ) ) { return false; }
                    uint32_t corners[3]; detail::Corners( n, ci, col.diagonal, tr, corners );
                    for ( uint32_t si = col.first[tr]; si < uint32_t( col.first[tr] ) + col.count[tr]; ++si ) {
                        for ( int role = 0; role < 2; ++role ) {
                            int64_t p[3][3];
                            for ( int k = 0; k < 3; ++k ) {
                                const uint16_t vi = t.spans[si].sample[role * 3 + k];
                                if ( vi >= t.numSamples ) { return false; }
                                const Sample& s = t.samples[vi];
                                const int64_t x = ( corners[k] % ( n + 1 ) ) * t.step;
                                const int64_t y = ( corners[k] / ( n + 1 ) ) * t.step;
                                if ( s.x < 0 || s.x > 1024 || s.y < 0 || s.y > 1024 ||
                                     detail::Abs( s.x - x ) > 32 || detail::Abs( s.y - y ) > 32 ||
                                     ( ( x == 0 || x == 1024 ) && s.x != x ) ||
                                     ( ( y == 0 || y == 1024 ) && s.y != y ) ) { return false; }
                                detail::Point( t, vi, p[k] );
                            }
                            if ( detail::Orient( p[0], p[1], p[2] ) < 0 ) { return false; }
                        }
                    }
                }
            }
        }
        if ( numTiles == 0 ) { return true; }
        tiles_.assign( tiles, tiles + numTiles );
        heads_.assign( 255 * 255, -1 ); next_.resize( numTiles ); offsets_.resize( numTiles );
        uint32_t totalCols = 0, totalCaps = 0;
        for ( const Tile& t : tiles_ ) {
            totalCols += t.numCols + 1;
            for ( uint32_t c = 0; c < t.numCols; ++c ) { totalCaps += 2 * ( t.cols[c].count[0] + t.cols[c].count[1] ); }
        }
        first_.reserve( totalCols ); caps_.reserve( totalCaps );
        for ( uint32_t ti = numTiles; ti-- > 0; ) {
            const Tile& t = tiles_[ti];
            const int slot = ( t.origin[1] / 1024 + 127 ) * 255 + t.origin[0] / 1024 + 127;
            next_[ti] = heads_[slot]; heads_[slot] = int32_t( ti );
        }
        for ( uint32_t ti = 0; ti < numTiles; ++ti ) {
            const Tile& t = tiles_[ti]; offsets_[ti] = uint32_t( first_.size() );
            for ( uint32_t ci = 0; ci < t.numCols; ++ci ) {
                first_.push_back( uint32_t( caps_.size() ) );
                const Column& col = t.cols[ci];
                for ( uint8_t tr = 0; tr < 2; ++tr ) {
                    for ( uint32_t si = col.first[tr]; si < uint32_t( col.first[tr] ) + col.count[tr]; ++si ) {
                        for ( uint8_t role = 0; role < 2; ++role ) {
                            detail::Cap c{}; c.ref = { ti, ci, uint16_t( si ), tr, role };
                            int64_t p[3][3], u[3], v[3];
                            const Span& span = t.spans[si];
                            const int base = role == 0 ? 3 : 0;
                            for ( int k = 0; k < 3; ++k ) {
                                detail::Point( t, span.sample[base + k], p[k] );
                                c.xy[k][0] = int32_t( p[k][0] ); c.xy[k][1] = int32_t( p[k][1] );
                            }
                            c.z = p[0][2];
                            for ( int k = 0; k < 3; ++k ) { u[k] = ( p[1][k] - p[0][k] ) / 32; v[k] = ( p[2][k] - p[0][k] ) / 32; }
                            c.n[0] = u[1] * v[2] - u[2] * v[1]; c.n[1] = u[2] * v[0] - u[0] * v[2];
                            c.n[2] = u[0] * v[1] - u[1] * v[0];
                            for ( int k = 0; k < 3; ++k ) { c.n2 += c.n[k] * c.n[k]; c.planeGuard += 4 * detail::Abs( c.n[k] ); }
                            if ( c.n[2] != 0 ) {
                                const double scale = ( role == 0 ? 1.0 : -1.0 ) / std::sqrt( double( c.n2 ) );
                                for ( int k = 0; k < 3; ++k ) { c.unit[k] = double( c.n[k] ) * scale; }
                                int64_t perimeterL1 = 0;
                                for ( int k = 0; k < 3; ++k ) { for ( int a = 0; a < 2; ++a ) { perimeterL1 += detail::Abs( p[( k + 1 ) % 3][a] - p[k][a] ); } }
                                const int64_t area = c.n[2] * 1024;
                                for ( int a = 0; a < 2; ++a ) {
                                    const int64_t lo = std::min( p[0][a], std::min( p[1][a], p[2][a] ) );
                                    const int64_t hi = std::max( p[0][a], std::max( p[1][a], p[2][a] ) );
                                    const int64_t margin = ( 3 * perimeterL1 * ( hi - lo ) + area - 1 ) / area + 1;
                                    c.low[a] = int32_t( std::max( -( int64_t( 1 ) << 23 ), lo - margin ) );
                                    c.high[a] = int32_t( std::min( int64_t( 1 ) << 23, hi + margin ) );
                                }
                            }
                            caps_.push_back( c );
                            for ( int k = 0; k < 3; ++k ) {
                                if ( ( span.flags & ( 1u << ( ( role == 0 ? 0 : 3 ) + k ) ) ) == 0 ) { continue; }
                                Segment s{}; const int j = ( k + 1 ) % 3;
                                const bool flip = detail::PointLess( p[j], p[k] );
                                for ( int a = 0; a < 3; ++a ) { s.a[a] = p[flip ? j : k][a]; s.b[a] = p[flip ? k : j][a]; }
                                segments_.push_back( s );
                            }
                        }
                    }
                }
            }
            first_.push_back( uint32_t( caps_.size() ) );
        }
        std::sort( segments_.begin(), segments_.end(), detail::SegmentLess );
        segments_.erase( std::unique( segments_.begin(), segments_.end(), detail::SegmentEqual ), segments_.end() );
        for ( uint32_t i = 0; i < segments_.size(); ++i ) {
            const Segment& s = segments_[i];
            // Six grid steps conservatively cover 3 perpendicular + 3 end steps.
            const int64_t x0 = detail::FloorDiv( std::min( s.a[0], s.b[0] ) - 6, 4096 );
            const int64_t x1 = detail::FloorDiv( std::max( s.a[0], s.b[0] ) + 6, 4096 );
            const int64_t y0 = detail::FloorDiv( std::min( s.a[1], s.b[1] ) - 6, 4096 );
            const int64_t y1 = detail::FloorDiv( std::max( s.a[1], s.b[1] ) + 6, 4096 );
            for ( int64_t y = y0; y <= y1; ++y ) { for ( int64_t x = x0; x <= x1; ++x ) { buckets_[detail::Key( x, y )].push_back( i ); } }
        }
        return true;
    }
    uint32_t NumTiles() const { return uint32_t( tiles_.size() ); }
    const Tile& GetTile( uint32_t i ) const { return tiles_[i]; } // i < NumTiles()
    struct MemoryEstimate {
        uint64_t caps, columns, tileLookup, tiles, segments, buckets, object;
        uint64_t Total() const { return caps + columns + tileLookup + tiles + segments + buckets + object; }
    };
    MemoryEstimate EstimatedMemory() const {
        MemoryEstimate m{};
        m.caps = caps_.capacity() * sizeof( detail::Cap );
        m.columns = ( offsets_.capacity() + first_.capacity() ) * sizeof( uint32_t );
        m.tileLookup = ( next_.capacity() + heads_.capacity() ) * sizeof( int32_t );
        m.tiles = tiles_.capacity() * sizeof( Tile );
        m.segments = segments_.capacity() * sizeof( Segment );
        m.object = sizeof( *this );
        // Hash bookkeeping and allocator costs vary: this is an estimate, not RSS.
        m.buckets = buckets_.bucket_count() * sizeof( void* );
        for ( const auto& b : buckets_ ) { m.buckets += sizeof( b ) + 2 * sizeof( void* ) + b.second.capacity() * sizeof( uint32_t ); }
        return m;
    }
    uint64_t EstimatedBytes() const { return EstimatedMemory().Total(); }
private:
    std::vector<Tile> tiles_;
    std::vector<int32_t> heads_, next_;
    std::vector<uint32_t> offsets_, first_;
    std::vector<detail::Cap> caps_;
    std::vector<Segment> segments_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> buckets_;
    friend bool FindCap( const Index&, const int64_t[3], const float[3], CapRef* );
    friend uint32_t NumCreaseSegments( const Index& );
    friend const Segment& CreaseSegment( const Index&, uint32_t );
    friend bool EdgeOnCrease( const Index&, const int64_t[3], const int64_t[3] );
};

inline bool FindCap( const Index& index, const int64_t p[3], const float normal[3], CapRef* out ) {
    if ( out == nullptr || index.tiles_.empty() || !detail::InRange( p ) || normal[2] == 0.0f ) { return false; }
    double f[3], length2 = 0;
    for ( int k = 0; k < 3; ++k ) { if ( !std::isfinite( normal[k] ) ) { return false; } f[k] = normal[k]; length2 += f[k] * f[k]; }
    const double inv = 1.0 / std::sqrt( length2 );
    for ( double& v : f ) { v *= inv; }
    const int64_t tx = detail::FloorDiv( p[0], 32768 ), ty = detail::FloorDiv( p[1], 32768 );
    // Tile bins and their linked lists follow the supplied canonical tile order.
    // Neighbour bins include exact borders and tolerated points just outside them.
    for ( int64_t y = std::max( int64_t( -127 ), ty - 1 ); y <= std::min( int64_t( 127 ), ty + 1 ); ++y ) {
        for ( int64_t x = std::max( int64_t( -127 ), tx - 1 ); x <= std::min( int64_t( 127 ), tx + 1 ); ++x ) {
            for ( int32_t ti = index.heads_[( y + 127 ) * 255 + x + 127]; ti >= 0; ti = index.next_[ti] ) {
                const Tile& t = index.tiles_[ti]; const int64_t n = 1024 / t.step;
                const int64_t cx = detail::FloorDiv( p[0] - int64_t( t.origin[0] ) * 32, t.step * 32 );
                const int64_t cy = detail::FloorDiv( p[1] - int64_t( t.origin[1] ) * 32, t.step * 32 );
                for ( int64_t j = std::max( int64_t( 0 ), cy - 1 ); j <= std::min( n - 1, cy + 1 ); ++j ) {
                    for ( int64_t i = std::max( int64_t( 0 ), cx - 1 ); i <= std::min( n - 1, cx + 1 ); ++i ) {
                        const uint32_t c = index.offsets_[ti] + uint32_t( j * n + i );
                        for ( uint32_t k = index.first_[c]; k < index.first_[c + 1]; ++k ) {
                            if ( detail::Accept( index.caps_[k], p, f ) ) { *out = index.caps_[k].ref; return true; }
                        }
                    }
                }
            }
        }
    }
    return false; // *out unchanged on miss
}

inline uint8_t BlendAt( const Index& index, const CapRef& cap, const int64_t p[3] ) {
    if ( !detail::InRange( p ) || cap.tile >= index.NumTiles() || cap.tri > 1 || cap.role > 1 ) { return 0; }
    const Tile& t = index.GetTile( cap.tile );
    if ( cap.column >= t.numCols ) { return 0; }
    const Column& c = t.cols[cap.column];
    if ( cap.span < c.first[cap.tri] || uint32_t( cap.span ) >= uint32_t( c.first[cap.tri] ) + c.count[cap.tri] ) { return 0; }
    const Span& s = t.spans[cap.span]; const int base = cap.role == 0 ? 3 : 0;
    int64_t v[3][3]; uint8_t blend[3];
    for ( int k = 0; k < 3; ++k ) {
        detail::Point( t, s.sample[base + k], v[k] ); blend[k] = t.samples[s.sample[base + k]].blend;
        if ( p[0] == v[k][0] && p[1] == v[k][1] ) { return blend[k]; }
    }
    if ( blend[0] == blend[1] && blend[1] == blend[2] ) { return blend[0]; }
    if ( detail::Orient( v[0], v[1], v[2] ) == 0 ) { return 0; }
    int64_t sum = 0, weighted = 0;
    for ( int k = 0; k < 3; ++k ) {
        const int64_t w = std::max( int64_t( 0 ), detail::Orient( v[( k + 1 ) % 3], v[( k + 2 ) % 3], p ) );
        sum += w; weighted += w * blend[k];
    }
    return sum == 0 ? 0 : uint8_t( ( 2 * weighted + sum ) / ( 2 * sum ) );
}
inline uint32_t NumCreaseSegments( const Index& index ) { return uint32_t( index.segments_.size() ); }
inline const Segment& CreaseSegment( const Index& index, uint32_t i ) { return index.segments_[i]; } // i < count
inline bool EdgeOnCrease( const Index& index, const int64_t a[3], const int64_t b[3] ) {
    if ( !detail::InRange( a ) || !detail::InRange( b ) ) { return false; }
    const auto bucket = index.buckets_.find( detail::Key( detail::FloorDiv( a[0], 4096 ), detail::FloorDiv( a[1], 4096 ) ) );
    if ( bucket == index.buckets_.end() ) { return false; }
    for ( uint32_t i : bucket->second ) {
        if ( detail::OnSegment( index.segments_[i], a ) && detail::OnSegment( index.segments_[i], b ) ) { return true; }
    }
    return false;
}
} // namespace terrainmap
#endif
