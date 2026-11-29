// ExactTerrain part T5 -- exact queries (M2.8).
//
// Derivation. For e1=p1-p0, e2=p2-p0 and n=e1 cross e2, D=n.z>0,
// z=z0-(n.x*(x-x0)+n.y*(y-y0))/D. At the centroid z=sum(z_i)/3.
// Multiplication of the clearance margin by 3D gives
// M3=D*(sum(g_i)-sum(f_i))-3*H*D-3*r*(|nf.x|+|nf.y|+|ng.x|+|ng.y|).
// Its sign is exact in I128 even for arbitrary int16 samples and int32 r,H.
// Triangle/box intersection uses all five separating axes; touching a boundary
// separates because the triangle is closed and the box is open. r=0 is empty.
//
// For cap blending put q=p-w*v0. The homogeneous barycentric numerators,
// after cancelling one w, are l1=det(q,e2), l2=det(e1,q), l0=wD-l1-l2.
// n.q=0 checks the plane; l_i/(wD) are the weights, including on edges.
// On a side let t=A/B, B=w*abs(e_axis)>0, with the dominant XY axis.
// U=abs(e_axis)*(pz-w*zb0)-A*(zb1-zb0),
// V=B*(zt0-zb0)+A*((zt1-zt0)-(zb1-zb0)), so s=U/V.
// Bb=B*b0+A*(b1-b0), Bt=B*t0+A*(t1-t0). The final value is
// [Bb*(V-U)+Bt*U]/(B*V), or Bb/B when V=0. No intermediate division
// or rounding occurs; floor((2*n+d)/(2*d)) implements half up.
// The opposite cap weight vanishes on an edge; s=0/1 gives the same line
// value on a side, and t=0/1 gives the shared vertical edge's affine value.
// Thus both faces give the same byte when they hold the same samples at the
// edge's endpoints. I128 handles cap numerators; I256 handles side products.
//
// Contact: a standing box rests on the triangle under its support corner,
// centroid+r*(sgn(df/dx),sgn(df/dy)), up to r*sqrt(2) away (24 units per
// sloped axis for aas48), usually in a neighbouring triangle. Headroom's
// uniformity scan covers the triangles met by the box. The clearance interval
// starts at f+r*(|df/dx|+|df/dy|), not f: sample compiled AAS at or above
// that height, and use the support corner when joining an AAS floor to a span.
// IsFloor depends on (key,orient) only, for fixed gravity and threshold.
// NOFIT is a fact (director's rule, 2026-10-31): m<0 and either both support
// corners lie in the closed triangle T (floor c+r*sgn(grad f) = c-r*sgn(nf.xy),
// ceiling c-r*sgn(grad g) = c+r*sgn(ng.xy), sgn(0)=0), or the uniformity scan
// passes. Proof: T's own prisms bound the box over box & T, so the floor under
// the box is >= f+r(|df/dx|+|df/dy|) at its corner in T and the ceiling <=
// g-r(|dg/dx|+|dg/dy|) at its corner in T; with a uniform box both are exact.
// m<0 otherwise (a support corner off T, box not uniform) is CREASE: at a
// convex crease the true clearance can exceed the own-plane inequality.
//
// Invalid Headroom input returns CREASE (no claim). Required: positive step
// dividing 1024, N*N columns, in-range column/tri/local span and every accessed
// span/sample, non-null accessed arrays, nonnegative r,H, CCW floor XY, and
// matching floor/ceiling XY. Noncanonical IsFloor key or orient not +/-1 is
// false. Non-null pointers must address their advertised storage; output bounds
// arrays have three entries. Null bounds outputs are ignored. Float results
// assume IEEE binary32 round-to-nearest, gradual underflow (no FTZ/DAZ),
// correctly rounded float sqrt, and FP contraction disabled (TC2).
#ifndef EXACT_PART_T5_QUERIES_H
#define EXACT_PART_T5_QUERIES_H

#include <cstdint>
#include <cstddef>
#include <cmath>
#include "C0_decls.h"
#include "T0_decls.h"
#include "C1_arith.h"
#include "C2_triple.h"

namespace exact { namespace terrain {
namespace queries_detail {
namespace arithmetic = exact::detail;

inline int32_t Saturate( int64_t v ) {
    return v < INT32_MIN ? INT32_MIN : ( v > INT32_MAX ? INT32_MAX : static_cast<int32_t>( v ) );
}
inline int64_t Abs( int64_t v ) { return v < 0 ? -v : v; } // Inputs have magnitude <2^34.
inline I128 Times( I128 v, int64_t factor ) {
    // All callers' operands are bounded below; their products fit I128.
    bool exceeds = false;
    return arithmetic::MulI64( v, factor, &exceeds );
}
inline I128 Offset( int64_t coordinate, int64_t w, int64_t vertex ) {
    return arithmetic::Sub( arithmetic::FromI64( coordinate ), exact::Mul( w, vertex ) );
}
inline Point Relative( const Sample& s ) { return { s.x, s.y, s.z }; }
inline Point MapPoint( const Tile& t, const Sample& s ) {
    return { int64_t(t.origin[0]) + s.x, int64_t(t.origin[1]) + s.y, int64_t(t.origin[2]) + s.z };
}
inline Point Cross( const Point p[3] ) {
    // Each difference is <=65535, so each cross component has magnitude <2^33.
    const int64_t ax = p[1].x-p[0].x, ay = p[1].y-p[0].y, az = p[1].z-p[0].z;
    const int64_t bx = p[2].x-p[0].x, by = p[2].y-p[0].y, bz = p[2].z-p[0].z;
    return { ay*bz-az*by, az*bx-ax*bz, ax*by-ay*bx };
}
inline bool ReadCap( const Tile& t, uint32_t index, bool top, Point out[3] ) {
    if ( t.spans == nullptr || index >= t.numSpans || t.samples == nullptr ) { return false; }
    const Span& s = t.spans[index];
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t sample = s.sample[k+(top ? 3 : 0)];
        if ( sample >= t.numSamples ) { return false; }
        out[k] = Relative( t.samples[sample] );
    }
    return true;
}
inline bool Key( const Point p[3], Plane* key ) {
    return exact::PlaneFromPoints( p[0], p[1], p[2], key, nullptr ) == OK;
}
inline bool SameKey( const Plane& a, const Plane& b ) {
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d;
}
inline bool SpanRange( const Tile& t, const Column& c, uint32_t tri ) {
    return uint32_t(c.first[tri])+uint32_t(c.count[tri]) <= t.numSpans &&
        ( c.count[tri] == 0 || t.spans != nullptr );
}

inline int64_t VertexIndex( const Sample& s, uint32_t step, uint32_t n ) {
    // Valid I1 samples have nonnegative XY, and their rounded vertex is unique.
    // Signed intermediates also keep arbitrary int16 coordinates harmless.
    const int64_t i = ( 2*int64_t(s.x)+step )/( 2*int64_t(step) );
    const int64_t j = ( 2*int64_t(s.y)+step )/( 2*int64_t(step) );
    return j*(int64_t(n)+1)+i;
}
inline bool VertexXY( const Tile& t, uint32_t n, uint32_t i, uint32_t j, Point* p ) {
    *p = { int64_t(i)*t.step, int64_t(j)*t.step, 0 };
    if ( t.numSamples == 0 ) { return true; }
    if ( t.samples == nullptr ) { return false; }
    const int64_t wanted = int64_t(j)*(int64_t(n)+1)+i;
    uint32_t lo = 0, hi = t.numSamples;
    while ( lo < hi ) {
        const uint32_t mid = lo+(hi-lo)/2;
        if ( VertexIndex( t.samples[mid], t.step, n ) < wanted ) { lo = mid+1; }
        else { hi = mid; }
    }
    if ( lo < t.numSamples && VertexIndex( t.samples[lo], t.step, n ) == wanted ) {
        p->x = t.samples[lo].x; p->y = t.samples[lo].y;
    }
    return true;
}
inline bool Footprint( const Tile& t, uint32_t n, uint32_t column, uint32_t tri, Point p[3] ) {
    const Column& c = t.cols[column];
    if ( c.diagonal > 1 || !SpanRange( t, c, tri ) ) { return false; }
    if ( c.count[tri] != 0 ) { return ReadCap( t, c.first[tri], false, p ); }
    static constexpr uint8_t offsets[2][2][3][2] = {
        { { {0,0}, {1,0}, {1,1} }, { {0,0}, {1,1}, {0,1} } },
        { { {0,0}, {1,0}, {0,1} }, { {1,0}, {1,1}, {0,1} } }
    };
    const uint32_t i = column%n, j = column/n;
    for ( uint32_t k = 0; k < 3; ++k ) {
        if ( !VertexXY( t, n, i+offsets[c.diagonal][tri][k][0],
                j+offsets[c.diagonal][tri][k][1], &p[k] ) ) { return false; }
    }
    return true;
}
inline bool Separated( const Point p[3], int64_t cx, int64_t cy, int64_t radius,
                       int64_t ax, int64_t ay ) {
    // Scaled sample XY <2^17, axes <2^16, C <2^17, radius <3*2^31:
    // projection/radius products and their sums have magnitude <2^51.
    int64_t lo = 3*(ax*p[0].x+ay*p[0].y), hi = lo;
    for ( uint32_t k = 1; k < 3; ++k ) {
        const int64_t v = 3*(ax*p[k].x+ay*p[k].y);
        if ( v < lo ) { lo = v; }
        if ( v > hi ) { hi = v; }
    }
    const int64_t center = ax*cx+ay*cy, extent = radius*(Abs(ax)+Abs(ay));
    return hi <= center-extent || lo >= center+extent;
}
inline bool Meets( const Point p[3], int64_t cx, int64_t cy, int64_t radius ) {
    if ( radius == 0 || Separated(p,cx,cy,radius,1,0) || Separated(p,cx,cy,radius,0,1) ) { return false; }
    for ( uint32_t k = 0; k < 3; ++k ) {
        const uint32_t next = (k+1)%3;
        const int64_t dx = p[next].x-p[k].x, dy = p[next].y-p[k].y;
        if ( dx != 0 || dy != 0 ) {
            if ( Separated(p,cx,cy,radius,-dy,dx) ) { return false; }
        }
    }
    return true;
}

inline int64_t Sgn( int64_t v ) { return v > 0 ? 1 : ( v < 0 ? -1 : 0 ); }
// The point (x3/3, y3/3) in the closed CCW triangle p (D > 0). |x3|,|y3| < 2^34,
// 3*p and edge components < 2^18: each cross product is below 2^53.
inline bool InClosed( const Point p[3], int64_t x3, int64_t y3 ) {
    for ( uint32_t k = 0; k < 3; ++k ) {
        const Point& a = p[k]; const Point& b = p[(k+1)%3];
        if ( (b.x-a.x)*(y3-3*a.y)-(b.y-a.y)*(x3-3*a.x) < 0 ) { return false; }
    }
    return true;
}

inline uint8_t RoundByte( I128 numerator, I128 denominator ) {
    const I128 q = arithmetic::DivFloor( arithmetic::Add( arithmetic::Add(numerator,numerator), denominator ),
        arithmetic::Add(denominator,denominator) );
    return static_cast<uint8_t>( q.lo ); // Convex interpolation gives 0..255.
}
inline uint8_t RoundByte( arithmetic::I256 numerator, arithmetic::I256 denominator ) {
    const arithmetic::I256 q = arithmetic::DivFloor(
        arithmetic::Add( arithmetic::Add(numerator,numerator), denominator ), arithmetic::Add(denominator,denominator) );
    return static_cast<uint8_t>( q.w[0] );
}
} // namespace queries_detail

inline void TileBounds( const Tile& t, const FoldParams&, int32_t mins[3], int32_t maxs[3] ) {
    int64_t zlo = 0, zhi = 0;
    if ( t.samples != nullptr && t.numSamples != 0 ) {
        zlo = zhi = t.samples[0].z;
        for ( uint32_t i = 1; i < t.numSamples; ++i ) {
            if ( t.samples[i].z < zlo ) { zlo = t.samples[i].z; }
            if ( t.samples[i].z > zhi ) { zhi = t.samples[i].z; }
        }
    }
    for ( uint32_t a = 0; a < 3; ++a ) {
        int64_t lo = int64_t(t.origin[a])+(a == 2 ? zlo : 0);
        int64_t hi = int64_t(t.origin[a])+(a == 2 ? zhi : 1024);
        if ( mins != nullptr ) { mins[a] = queries_detail::Saturate(lo); }
        if ( maxs != nullptr ) { maxs[a] = queries_detail::Saturate(hi); }
    }
}

inline bool IsFloorG( const Plane& key, int orient, float minFloorCos, const float gravity[3] ) {
    if ( gravity == nullptr ) { return false; }
    Triple triple;
    if ( exact::CanonicalTriple(key,orient,&triple) != OK ) { return false; }
    float plane[4]; exact::EngineFloatPlane(triple,plane);
    const float x = gravity[0], y = gravity[1], z = gravity[2];
    const float sqr = exact::detail::TripleFloatAdd( exact::detail::TripleFloatAdd(
        exact::detail::TripleFloatMul(x,x), exact::detail::TripleFloatMul(y,y) ), exact::detail::TripleFloatMul(z,z) );
    volatile float inv = sqr > 0x1p-126f ? std::sqrt( exact::detail::TripleFloatDiv(1.0f,sqr) ) : 1e30f;
    const float ix = -exact::detail::TripleFloatMul(x,inv);
    const float iy = -exact::detail::TripleFloatMul(y,inv);
    const float iz = -exact::detail::TripleFloatMul(z,inv);
    const float dot = exact::detail::TripleFloatAdd( exact::detail::TripleFloatAdd(
        exact::detail::TripleFloatMul(plane[0],ix), exact::detail::TripleFloatMul(plane[1],iy) ),
        exact::detail::TripleFloatMul(plane[2],iz) );
    return dot > minFloorCos;
}
inline bool IsFloor( const Plane& key, int orient, float minFloorCos ) {
    const float gravity[3] = { 0.0f, 0.0f, -1050.0f };
    return IsFloorG(key,orient,minFloorCos,gravity);
}

inline uint32_t Headroom( const Tile& t, uint32_t column, uint32_t tri, uint32_t span,
                          int32_t halfWidth, int32_t height ) {
    using namespace queries_detail;
    if ( t.step == 0 || 1024%t.step != 0 || halfWidth < 0 || height < 0 ) { return CREASE; }
    const uint32_t n = 1024/t.step;
    if ( t.numCols != n*n || t.cols == nullptr || column >= t.numCols || tri > 1 || t.spans == nullptr ) { return CREASE; }
    const Column& own = t.cols[column];
    if ( own.diagonal > 1 || !SpanRange(t,own,tri) || span >= own.count[tri] ) { return CREASE; }
    const uint32_t index = uint32_t(own.first[tri])+span;
    Point f[3], g[3]; Plane floorKey, ceilingKey;
    if ( !ReadCap(t,index,true,f) || !Key(f,&floorKey) ) { return CREASE; }
    const Point nf = Cross(f);
    if ( nf.z <= 0 ) { return CREASE; }
    const bool ceiling = span+1 < own.count[tri];
    const int64_t cx = f[0].x+f[1].x+f[2].x, cy = f[0].y+f[1].y+f[2].y;   // 3 * centroid
    const int64_t radius = 3*int64_t(halfWidth);
    bool negative = false;
    if ( ceiling ) {
        if ( !ReadCap(t,index+1,false,g) || !Key(g,&ceilingKey) ) { return CREASE; }
        for ( uint32_t k = 0; k < 3; ++k ) {
            if ( f[k].x != g[k].x || f[k].y != g[k].y ) { return CREASE; }
        }
        const Point ng = Cross(g);
        const int64_t delta = g[0].z+g[1].z+g[2].z-f[0].z-f[1].z-f[2].z;
        const int64_t slopes = Abs(nf.x)+Abs(nf.y)+Abs(ng.x)+Abs(ng.y);
        const I128 m3 = arithmetic::Sub( arithmetic::Sub( exact::Mul(nf.z,delta),
            exact::Mul(3*int64_t(height),nf.z) ), exact::Mul(3*int64_t(halfWidth),slopes) );
        negative = arithmetic::Sign(m3) < 0;
        // NOFIT is a fact when both support corners lie in closed T (see the header).
        if ( negative && InClosed(f,cx-radius*Sgn(nf.x),cy-radius*Sgn(nf.y)) &&
             InClosed(f,cx+radius*Sgn(ng.x),cy+radius*Sgn(ng.y)) ) { return NOFIT; }
    }
    // Otherwise the verdict needs a uniform box: every failure below is CREASE.
    const uint32_t uniform = negative ? NOFIT : FITS;
    if ( halfWidth == 0 ) { return uniform; }
    if ( cx-radius < 0 || cx+radius > 3072 || cy-radius < 0 || cy+radius > 3072 ) { return CREASE; }
    for ( uint32_t col = 0; col < t.numCols; ++col ) {
        for ( uint32_t tr = 0; tr < 2; ++tr ) {
            if ( col == column && tr == tri ) { continue; }
            Point footprint[3];
            if ( !Footprint(t,n,col,tr,footprint) ) { return CREASE; }
            if ( Cross(footprint).z <= 0 ) { return CREASE; }
            if ( !Meets(footprint,cx,cy,radius) ) { continue; }
            const Column& c = t.cols[col];
            bool match = false;
            for ( uint32_t j = 0; j < c.count[tr]; ++j ) {
                const uint32_t candidate = uint32_t(c.first[tr])+j;
                Point cap[3]; Plane key;
                if ( !ReadCap(t,candidate,true,cap) ) { return CREASE; }
                if ( !Key(cap,&key) || !SameKey(key,floorKey) ) { continue; }
                if ( !ceiling ) {
                    if ( j+1 == c.count[tr] ) { match = true; break; }
                } else if ( j+1 < c.count[tr] ) {
                    if ( !ReadCap(t,candidate+1,false,cap) ) { return CREASE; }
                    if ( Key(cap,&key) && SameKey(key,ceilingKey) ) { match = true; break; }
                }
            }
            if ( !match ) { return CREASE; }
        }
    }
    return uniform;
}

inline uint32_t SpanIndexById( const Tile& t, uint32_t spanId ) {
    if ( t.spans != nullptr ) {
        for ( uint32_t i = 0; i < t.numSpans; ++i ) { if ( t.spans[i].id == spanId ) { return i; } }
    }
    return UINT32_C(0xffffffff);
}

inline Status BlendAtIndex( const Tile& t, uint32_t spanIndex, uint8_t role, const RPoint& p, uint8_t* blend ) {
    using namespace queries_detail;
    if ( blend == nullptr || spanIndex >= t.numSpans || t.spans == nullptr || role > ROLE_SIDE2 ) { return BADINPUT; }
    const Span& span = t.spans[spanIndex];
    if ( t.samples == nullptr ) { return BADINPUT; }
    // Validate all six before the rational-point budget, in the frozen order.
    for ( uint32_t k = 0; k < 6; ++k ) { if ( span.sample[k] >= t.numSamples ) { return BADINPUT; } }
    if ( !exact::detail::RPointBudget(p) ) { return OUT_OF_RANGE; }
    if ( role == ROLE_TOP || role == ROLE_BOTTOM ) {
        Point v[3]; uint8_t b[3];
        for ( uint32_t k = 0; k < 3; ++k ) {
            const Sample& sample = t.samples[span.sample[k+(role == ROLE_TOP ? 3 : 0)]];
            v[k] = MapPoint(t,sample); b[k] = sample.blend;
        }
        const Point normal = Cross(v);
        if ( normal.z == 0 ) { return BADINPUT; }
        const I128 qx = Offset(p.x,p.w,v[0].x), qy = Offset(p.y,p.w,v[0].y), qz = Offset(p.z,p.w,v[0].z);
        // |q|<2^70, |n|<2^33: dot magnitude <2^105, safely I128.
        const I128 side = arithmetic::Add( arithmetic::Add(Times(qx,normal.x),Times(qy,normal.y)),Times(qz,normal.z) );
        if ( arithmetic::Sign(side) != 0 ) { return BADINPUT; }
        I128 denominator = exact::Mul(p.w,normal.z);
        I128 l[3];
        l[1] = arithmetic::Sub(Times(qx,v[2].y-v[0].y),Times(qy,v[2].x-v[0].x));
        l[2] = arithmetic::Sub(Times(qy,v[1].x-v[0].x),Times(qx,v[1].y-v[0].y));
        l[0] = arithmetic::Sub(arithmetic::Sub(denominator,l[1]),l[2]);
        if ( normal.z < 0 ) {
            denominator = arithmetic::Neg(denominator);
            for ( uint32_t k = 0; k < 3; ++k ) { l[k] = arithmetic::Neg(l[k]); }
        }
        for ( uint32_t k = 0; k < 3; ++k ) { if ( arithmetic::Sign(l[k]) < 0 ) { return BADINPUT; } }
        const I128 numerator = arithmetic::Add(arithmetic::Add(Times(l[0],b[0]),Times(l[1],b[1])),Times(l[2],b[2]));
        *blend = RoundByte(numerator,denominator);
        return OK;
    }
    const uint32_t k = role-ROLE_SIDE0, next = (k+1)%3;
    const Sample& b0 = t.samples[span.sample[k]], &b1 = t.samples[span.sample[next]];
    const Sample& t0 = t.samples[span.sample[k+3]], &t1 = t.samples[span.sample[next+3]];
    if ( b0.x != t0.x || b0.y != t0.y || b1.x != t1.x || b1.y != t1.y ) { return BADINPUT; }
    const Point v0 = MapPoint(t,b0);
    const int64_t ex = int64_t(b1.x)-b0.x, ey = int64_t(b1.y)-b0.y;
    if ( ex == 0 && ey == 0 ) { return BADINPUT; }
    const I128 qx = Offset(p.x,p.w,v0.x), qy = Offset(p.y,p.w,v0.y);
    if ( arithmetic::Sign(arithmetic::Sub(Times(qx,ey),Times(qy,ex))) != 0 ) { return BADINPUT; }
    const bool useX = Abs(ex) >= Abs(ey);
    const int64_t axis = useX ? ex : ey, extent = Abs(axis);
    I128 parameter = useX ? qx : qy;
    if ( axis < 0 ) { parameter = arithmetic::Neg(parameter); }
    const int64_t denominator = p.w*extent; // <2^53.
    if ( arithmetic::Sign(parameter) < 0 || exact::Cmp(parameter,arithmetic::FromI64(denominator)) > 0 ) { return BADINPUT; }
    const int64_t a = static_cast<int64_t>(parameter.lo); // 0<=a<=denominator<2^53.
    const int64_t dzb = int64_t(b1.z)-b0.z, dzt = int64_t(t1.z)-t0.z;
    const I128 u = arithmetic::Sub(Times(Offset(p.z,p.w,v0.z),extent),exact::Mul(a,dzb));
    const I128 v = arithmetic::Add(exact::Mul(denominator,int64_t(t0.z)-b0.z),exact::Mul(a,dzt-dzb));
    if ( arithmetic::Sign(u) < 0 || exact::Cmp(u,v) > 0 ) { return BADINPUT; }
    const I128 bb = arithmetic::Add(exact::Mul(denominator,b0.blend),exact::Mul(a,int64_t(b1.blend)-b0.blend));
    if ( arithmetic::Sign(v) == 0 ) {
        *blend = RoundByte(bb,arithmetic::FromI64(denominator));
    } else {
        const I128 bt = arithmetic::Add(exact::Mul(denominator,t0.blend),exact::Mul(a,int64_t(t1.blend)-t0.blend));
        // After membership tests 0<=u<=v<2^71, 0<=bb,bt<2^61. Products
        // may exceed I128 (up to 133 bits), so keep the final ratio in I256.
        const arithmetic::I256 numerator = arithmetic::Add(arithmetic::Mul(bb,arithmetic::Sub(v,u)),arithmetic::Mul(bt,u));
        *blend = RoundByte(numerator,arithmetic::Mul(arithmetic::FromI64(denominator),v));
    }
    return OK;
}
inline Status BlendAt( const Tile& t, uint32_t spanId, uint8_t role, const RPoint& p, uint8_t* blend ) {
    const uint32_t index = SpanIndexById(t,spanId);
    return index == UINT32_C(0xffffffff) ? BADINPUT : BlendAtIndex(t,index,role,p,blend);
}

}} // namespace exact::terrain
#endif // EXACT_PART_T5_QUERIES_H
