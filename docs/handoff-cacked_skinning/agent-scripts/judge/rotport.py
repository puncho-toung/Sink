# rotport.py - judge, phase 7, batch 2.
# A Python port (float64) of the rotational feature tests of neo/cm/CollisionModel_rotate.cpp as they stand in
# rbdoom-u7-ref, for a box trace model against a box model (one node, six polygons), with the changes of cm's
# fix-2, fix-3, fix-5 and fix-6 as switches and the exact culls the judge proposes as a further switch.
# It is my code, not the engine: every decision it reaches must be replayed in the engine before it counts as proven.
# Line numbers in comments are those of rbdoom-u7-ref/neo/cm/CollisionModel_rotate.cpp.
import math

CM_CLIP_EPSILON = 0.25
CM_BOX_EPSILON = 1.0
CM_PL_RANGE_EPSILON = 1e-4
ROTATION_AXIS_EPSILON = CM_CLIP_EPSILON * 0.25
ON_EPSILON = 0.1
INF = float('inf')
NAN = float('nan')

FRONT, BACK, CROSS = 0, 1, 3


def vadd(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def vsub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def vmul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def vdot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def vneg(a): return (-a[0], -a[1], -a[2])
def vlen(a): return math.sqrt(vdot(a, a))
def vnorm(a):
    l = vlen(a)
    return (a[0] / l, a[1] / l, a[2] / l)
def vcross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def fdiv(x, y):
    # IEEE division, as the C++ does it
    if y == 0.0:
        if x == 0.0 or x != x:
            return NAN
        return INF if (x > 0.0) == (math.copysign(1.0, y) > 0.0) else -INF
    return x / y


# idPlane as (a, b, c, d); Distance( p ) = n * p + d
def pl_dist(pl, p): return pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] + pl[3]
def pl_normal(pl): return (pl[0], pl[1], pl[2])
def pl_through(n, p): return (n[0], n[1], n[2], -vdot(n, p))


# idPluecker (Pluecker.h:278-296, :352-355)
def pk_from_line(s, e):
    return (s[0] * e[1] - e[0] * s[1], s[0] * e[2] - e[0] * s[2], s[0] - e[0],
            s[1] * e[2] - e[1] * s[2], s[2] - e[2], e[1] - s[1])
def pk_from_ray(s, d):
    return (s[0] * d[1] - d[0] * s[1], s[0] * d[2] - d[0] * s[2], -d[0],
            s[1] * d[2] - d[1] * s[2], -d[2], d[1])
def pk_pip(p, a):
    return p[0] * a[4] + p[1] * a[5] + p[2] * a[3] + p[4] * a[0] + p[5] * a[1] + p[3] * a[2]


# idVec3 * idMat3 (row vector)
def vec_mul_mat(v, m):
    return (m[0][0] * v[0] + m[1][0] * v[1] + m[2][0] * v[2],
            m[0][1] * v[0] + m[1][1] * v[1] + m[2][1] * v[2],
            m[0][2] * v[0] + m[1][2] * v[1] + m[2][2] * v[2])


# idRotation::ToMat3 (Rotation.cpp:61-111), angle in degrees
def rot_mat(vec, angle):
    a = angle * (math.pi / 180.0 * 0.5)
    s, c = math.sin(a), math.cos(a)
    x, y, z = vec[0] * s, vec[1] * s, vec[2] * s
    x2, y2, z2 = x + x, y + y, z + z
    xx, xy, xz = x * x2, x * y2, x * z2
    yy, yz, zz = y * y2, y * z2, z * z2
    wx, wy, wz = c * x2, c * y2, c * z2
    return ((1.0 - (yy + zz), xy - wz, xz + wy),
            (xy + wz, 1.0 - (xx + zz), yz - wx),
            (xz - wy, yz + wx, 1.0 - (xx + yy)))
def rot_point(p, origin, m):
    return vadd(vec_mul_mat(vsub(p, origin), m), origin)


# CM_RotatePoint (:63-82)
def cm_rotate_point(point, origin, axis, tanHalfAngle):
    p = vsub(point, origin)
    proj = vmul(axis, vdot(p, axis))
    v1 = vsub(p, proj)
    v2 = vcross(axis, v1)
    t = tanHalfAngle * tanHalfAngle
    d = 1.0 / (1.0 + t)
    s = 2.0 * tanHalfAngle * d
    c = (1.0 - t) * d
    return vadd(vadd(vsub(vmul(v1, c), vmul(v2, s)), proj), origin)


# idVec3::NormalVectors (Vector.h:892-911)
def normal_vectors(a):
    d = a[0] * a[0] + a[1] * a[1]
    if not d:
        left = (1.0, 0.0, 0.0)
    else:
        d = 1.0 / math.sqrt(d)
        left = (-a[1] * d, a[0] * d, 0.0)
    return left, vcross(left, a)


# bounds as ((minx,miny,minz),(maxx,maxy,maxz))
def b_intersect(a, b):
    for i in range(3):
        if b[1][i] < a[0][i] or b[0][i] > a[1][i]:
            return False
    return True
def b_contains(b, p):
    for i in range(3):
        if p[i] < b[0][i] or p[i] > b[1][i]:
            return False
    return True
def b_union(a, b):
    return (tuple(min(a[0][i], b[0][i]) for i in range(3)), tuple(max(a[1][i], b[1][i]) for i in range(3)))
def b_plane_parts(b, pl):
    c = tuple((b[0][i] + b[1][i]) * 0.5 for i in range(3))
    d1 = pl_dist(pl, c)
    d2 = abs((b[1][0] - c[0]) * pl[0]) + abs((b[1][1] - c[1]) * pl[1]) + abs((b[1][2] - c[2]) * pl[2])
    return d1, d2
def b_plane_side(b, pl, eps=ON_EPSILON):
    d1, d2 = b_plane_parts(b, pl)
    if d1 - d2 > eps:
        return FRONT
    if d1 + d2 < -eps:
        return BACK
    return CROSS
def b_plane_distance(b, pl):
    d1, d2 = b_plane_parts(b, pl)
    if d1 - d2 > 0.0:
        return d1 - d2
    if d1 + d2 < 0.0:
        return d1 + d2
    return 0.0


# BoundsForRotation (:1369-1409)
def bounds_for_rotation(origin, axis, start, end):
    radiusSqr = vdot(vsub(start, origin), vsub(start, origin))
    v1 = vcross(vsub(start, origin), axis)
    v2 = vcross(vsub(end, origin), axis)
    lo, hi = [0.0] * 3, [0.0] * 3
    for i in range(3):
        if (v1[i] > 0.0 and v2[i] < 0.0) or (v1[i] < 0.0 and v2[i] > 0.0):
            if (0.5 * (start[i] + end[i]) - origin[i]) > 0.0:
                lo[i] = min(start[i], end[i])
                hi[i] = origin[i] + math.sqrt(radiusSqr * (1.0 - axis[i] * axis[i]))
            else:
                lo[i] = origin[i] - math.sqrt(radiusSqr * (1.0 - axis[i] * axis[i]))
                hi[i] = max(start[i], end[i])
        elif start[i] > end[i]:
            lo[i], hi[i] = end[i], start[i]
        else:
            lo[i], hi[i] = start[i], end[i]
        lo[i] -= CM_BOX_EPSILON
        hi[i] += CM_BOX_EPSILON
    return (tuple(lo), tuple(hi))


class Cfg:
    def __init__(self, root='stock', cull='stock', furthest='stock', edge2='stock', vtest='stock', etest='stock'):
        self.vtest = vtest          # 'stock' | 'backstop': stock's test, and if it fails the crossing of the plane itself |
                                    # 'local': a vertex stop counts only if the vertex is over the polygon there; else
                                    # the crossing of the plane itself is looked for ( an experiment of the judge's )
        self.etest = etest          # 'stock' | 'local': an edge stop counts only if the lines meet on both edges
        self.root = root            # 'stock' | 'fix2'
        self.cull = cull            # 'stock' | 'none' (fix-3) | 'exact' (none, plus the two exact tests in the epsilon plane routine)
        self.furthest = furthest    # 'stock' | 'fix6'
        self.edge2 = edge2          # 'stock' | 'fix5' | 'fix5a' (second meeting only outside the in-between branch)
    def __repr__(self):
        return 'root=%s cull=%s furthest=%s edge2=%s vtest=%s etest=%s' % (self.root, self.cull, self.furthest, self.edge2, self.vtest, self.etest)


def solve(a, b, c, mode):
    # the quadratic of :744-771 and its three twins; returns ( ok, frac1, frac2 )
    if a == 0.0:
        if b == 0.0:
            return False, 0.0, 0.0
        return True, -c / (2.0 * b), 1e10
    d = b * b - c * a
    if d <= 0.0:
        return False, 0.0, 0.0
    sqrtd = math.sqrt(d)
    if mode == 'stock':
        q = (-b + sqrtd) if b > 0.0 else (-b - sqrtd)
    else:
        q = (-b - sqrtd) if b > 0.0 else (-b + sqrtd)
    return True, fdiv(q, a), fdiv(c, q)


def to_z(tw, p):
    return vec_mul_mat(vsub(p, tw.origin), tw.matrix)


# RotatePointThroughPlane (:690-795)
def rotate_point_through_plane(tw, point, plane, angle, minTan):
    tanHalfAngle = tw.maxTan
    p = to_z(tw, point)
    d = plane[3] + vdot(pl_normal(plane), tw.origin)
    normal = vec_mul_mat(pl_normal(plane), tw.matrix)
    v0 = normal[2] * p[2] + d
    v1 = normal[0] * p[1] - normal[1] * p[0]
    v2 = normal[0] * p[0] + normal[1] * p[1]
    ok, frac1, frac2 = solve(v0 - v2, v1, v0 + v2, tw.cfg.root)
    if not ok:
        return False, tanHalfAngle
    if angle < 0.0:
        frac1, frac2 = -frac1, -frac2
    if frac1 >= minTan and frac1 < tanHalfAngle:
        tanHalfAngle = frac1
    if frac2 >= minTan and frac2 < tanHalfAngle:
        tanHalfAngle = frac2
    if angle < 0.0:
        tanHalfAngle = -tanHalfAngle
    return True, tanHalfAngle


# PointFurthestFromPlane (:806-918); returns ( ok, tanHalfAngle, dir )
def point_furthest_from_plane(tw, point, plane, angle):
    p = to_z(tw, point)
    normal = vec_mul_mat(pl_normal(plane), tw.matrix)
    v1 = normal[0] * p[1] - normal[1] * p[0]
    v2 = normal[0] * p[0] + normal[1] * p[1]
    dir = -v1 if angle < 0.0 else v1
    if dir <= 0.0:
        return True, 0.0, dir
    ok, frac1, frac2 = solve(-v1, -v2, v1, tw.cfg.root)
    if not ok:
        return False, 0.0, dir
    if angle < 0.0:
        frac1, frac2 = -frac1, -frac2
    if frac1 < 0.0 and frac2 < 0.0:
        return False, 0.0, dir
    tanHalfAngle = frac1 if frac1 > frac2 else frac2
    if angle < 0.0:
        tanHalfAngle = -tanHalfAngle
    return True, tanHalfAngle, dir


# RotatePointThroughEpsilonPlane (:925-1025); returns ( ok, tanHalfAngle, collisionPoint, endDir, how )
def rotate_point_through_eps_plane(tw, point, endPoint, plane, angle, origin):
    n = pl_normal(plane)
    epsPlane = (plane[0], plane[1], plane[2], plane[3] - CM_CLIP_EPSILON)
    fail = (False, 0.0, None, None, None)
    d = pl_dist(epsPlane, origin)
    vec = vsub(point, origin)
    if d * d > vdot(vec, vec):
        return fail
    startDir = vcross(vsub(point, origin), tw.axis)
    if angle < 0.0:
        startDir = vneg(startDir)
    if vdot(startDir, n) >= 0.0:
        d = pl_dist(epsPlane, endPoint)
        if d >= 0.0:
            return fail
        endDir = vcross(vsub(endPoint, origin), tw.axis)
        if angle < 0.0:
            endDir = vneg(endDir)
        if vdot(endDir, n) > 0.0:
            return fail
    atFurthest = False
    how = 'cross'
    d = pl_dist(epsPlane, point)
    if d <= CM_PL_RANGE_EPSILON:
        ok, startTan, dir = point_furthest_from_plane(tw, point, plane, angle)
        if not ok:
            return fail
        if dir <= 0.0:
            # the judge's exact cull: a point behind the plane that moves further behind cannot cross it from the
            # front within 180 degrees
            if tw.cfg.cull == 'exact' and pl_dist(plane, point) < 0.0:
                return fail
            tanHalfAngle = 0.0
            how = 'in range, towards'
        elif abs(startTan) >= tw.maxTan:
            return fail
        else:
            ok, tanHalfAngle = rotate_point_through_plane(tw, point, epsPlane, angle, abs(startTan))
            how = 'in range, back in'
            if not ok:
                tanHalfAngle = startTan
                atFurthest = True
                how = 'in range, furthest'
    else:
        ok, tanHalfAngle = rotate_point_through_plane(tw, point, epsPlane, angle, 0.0)
        if not ok:
            return fail
    collisionPoint = point
    if tanHalfAngle != 0.0:
        collisionPoint = cm_rotate_point(point, tw.origin, tw.axis, tanHalfAngle)
    endDir = vcross(vsub(collisionPoint, origin), tw.axis)
    if angle < 0.0:
        endDir = vneg(endDir)
    if atFurthest:
        # the judge's second exact cull: a point that is behind the plane where it is furthest from it never was in front
        if tw.cfg.cull == 'exact' and pl_dist(plane, collisionPoint) < 0.0:
            return fail
        if tw.cfg.furthest == 'fix6':
            endDir = vneg(pl_normal(epsPlane))
    return True, tanHalfAngle, collisionPoint, endDir, how


class Obj:
    pass


def stab(pl, edges, cache_of):
    for i in range(len(edges)):
        pip = pk_pip(pl, cache_of(i))
        if edges[i] < 0:
            if pip > 0.0:
                return False
        else:
            if pip < 0.0:
                return False
    return True


def vertex_stop(tw, point, plane, angle, tanHalfAngle, collisionPoint, endDir, edges, cache_of):
    # returns ( accepted, tanHalfAngle, collisionPoint, note )
    n = pl_normal(plane)
    if tw.cfg.vtest != 'local':
        if stab(pk_from_ray(collisionPoint, endDir), edges, cache_of):
            return True, tanHalfAngle, collisionPoint, ''
        if tw.cfg.vtest != 'backstop':
            return False, tanHalfAngle, collisionPoint, ''
    elif stab(pk_from_ray(collisionPoint, vneg(n)), edges, cache_of):
        return True, tanHalfAngle, collisionPoint, ''
    # not over the polygon at the stop: it may still go through the polygon itself later in this turn
    ok, tp = rotate_point_through_plane(tw, point, plane, angle, abs(tanHalfAngle))
    if ok and abs(tp) < tw.maxTan:
        x = cm_rotate_point(point, tw.origin, tw.axis, tp) if tp != 0.0 else point
        if stab(pk_from_ray(x, vneg(n)), edges, cache_of):
            return True, tp, x, ', the plane itself'
    return False, tanHalfAngle, collisionPoint, ''


def signbit(n): return 1 if n < 0 else 0


# RotateTrmVertexThroughPolygon (:1032-1096)
def rotate_trm_vertex_through_polygon(tw, poly, v):
    L = tw.log
    if tw.cfg.cull == 'stock' and tw.isConvex and tw.axisIntersectsTrm and v.polygonSide:
        if L is not None: L.append(('TV', v.num, poly.num, 'culled: behind'))
        return
    if not b_intersect(v.rotationBounds, poly.bounds):
        if L is not None: L.append(('TV', v.num, poly.num, 'bounds apart'))
        return
    if b_plane_side(v.rotationBounds, poly.plane) != CROSS:
        if L is not None: L.append(('TV', v.num, poly.num, 'bounds do not cross the plane'))
        return
    ok, tanHalfAngle, collisionPoint, endDir, how = rotate_point_through_eps_plane(tw, v.p, v.endp, poly.plane, tw.angle, v.rotationOrigin)
    if L is not None: L.append(('TV', v.num, poly.num, 'eps plane: ok %s tan %r (max %r) %s' % (ok, tanHalfAngle, tw.maxTan, how)))
    if not ok:
        return
    if abs(tanHalfAngle) < tw.maxTan:
        acc, tanHalfAngle, collisionPoint, note = vertex_stop(tw, v.p, poly.plane, tw.angle, tanHalfAngle, collisionPoint, endDir,
                                                               poly.edges, lambda i: tw.polygonEdgePlueckerCache[i])
        if not acc:
            return
        how = how + note
        tw.maxTan = abs(tanHalfAngle)
        tw.contact = ('TRMVERTEX', 'trm vertex %d on model polygon %d (%s)' % (v.num, poly.num, how), collisionPoint, how)


# RotateVertexThroughTrmPolygon (:1103-1175)
def rotate_vertex_through_trm_polygon(tw, trmpoly, poly, v, rotationOrigin):
    L = tw.log
    if tw.cfg.cull == 'stock' and tw.isConvex and tw.axisIntersectsTrm and pl_dist(trmpoly.plane, v.p) < 0.0:
        if L is not None: L.append(('MV', v.num, trmpoly.num, 'culled: behind'))
        return
    if not b_contains(trmpoly.rotationBounds, v.p):
        if L is not None: L.append(('MV', v.num, trmpoly.num, 'outside the face bounds'))
        return
    dir = vsub(v.p, rotationOrigin)
    if vdot(dir, dir) < ROTATION_AXIS_EPSILON * ROTATION_AXIS_EPSILON:
        return
    endp = rot_point(v.p, tw.origin, tw.modelVertexRotation)
    ok, tanHalfAngle, collisionPoint, endDir, how = rotate_point_through_eps_plane(tw, v.p, endp, trmpoly.plane, -tw.angle, rotationOrigin)
    if L is not None: L.append(('MV', v.num, trmpoly.num, 'eps plane: ok %s tan %r (max %r) %s' % (ok, tanHalfAngle, tw.maxTan, how)))
    if not ok:
        return
    if abs(tanHalfAngle) < tw.maxTan:
        acc, tanHalfAngle, collisionPoint, note = vertex_stop(tw, v.p, trmpoly.plane, -tw.angle, tanHalfAngle, collisionPoint, endDir,
                                                               trmpoly.edges, lambda i: tw.edges[abs(trmpoly.edges[i])].pl)
        if not acc:
            return
        how = how + note
        tw.maxTan = abs(tanHalfAngle)
        tw.contact = ('MODELVERTEX', 'model vertex %d on trm polygon %d (%s)' % (v.num, trmpoly.num, how), v.p, how)


# RotateEdgeThroughEdge (:199-369)
def rotate_edge_through_edge(tw, pl1, vc, vd, minTan):
    tanHalfAngle = tw.maxTan
    pl2 = pk_from_line(to_z(tw, vc), to_z(tw, vd))
    v0 = pl2[0] * pl1[4] + pl2[4] * pl1[0]
    v1 = pl2[1] * pl1[2] - pl2[2] * pl1[1] + pl2[5] * pl1[3] - pl2[3] * pl1[5]
    v2 = pl2[1] * pl1[5] + pl2[2] * pl1[3] + pl2[5] * pl1[1] + pl2[3] * pl1[2]
    ok, frac1, frac2 = solve(v0 - v2, v1, v0 + v2, tw.cfg.root)
    if not ok:
        return False, tanHalfAngle
    if tw.angle < 0.0:
        frac1, frac2 = -frac1, -frac2
    if frac1 >= minTan and frac1 < tanHalfAngle:
        tanHalfAngle = frac1
    if frac2 >= minTan and frac2 < tanHalfAngle:
        tanHalfAngle = frac2
    if tw.angle < 0.0:
        tanHalfAngle = -tanHalfAngle
    return True, tanHalfAngle


# EdgeFurthestFromEdge (:380-511); returns ( ok, tanHalfAngle, dir )
def edge_furthest_from_edge(tw, pl1, vc, vd):
    pl2 = pk_from_line(to_z(tw, vc), to_z(tw, vd))
    v0 = pl2[0] * pl1[4] + pl2[4] * pl1[0]
    v1 = pl2[1] * pl1[2] - pl2[2] * pl1[1] + pl2[5] * pl1[3] - pl2[3] * pl1[5]
    v2 = pl2[1] * pl1[5] + pl2[2] * pl1[3] + pl2[5] * pl1[1] + pl2[3] * pl1[2]
    c = v0 + v2
    if tw.angle > 0.0:
        dir = v1 if c > 0.0 else -v1
    else:
        dir = -v1 if c > 0.0 else v1
    if dir <= 0.0:
        return True, 0.0, dir
    ok, frac1, frac2 = solve(-v1, -v2, v1, tw.cfg.root)
    if not ok:
        return False, 0.0, dir
    if tw.angle < 0.0:
        frac1, frac2 = -frac1, -frac2
    if frac1 < 0.0 and frac2 < 0.0:
        return False, 0.0, dir
    tanHalfAngle = frac1 if frac1 > frac2 else frac2
    if tw.angle < 0.0:
        tanHalfAngle = -tanHalfAngle
    return True, tanHalfAngle, dir


# CollisionBetweenEdgeBounds (:125-190)
def collision_between_edge_bounds(tw, va, vb, vc, vd, tanHalfAngle):
    at, bt = va, vb
    if tanHalfAngle != 0.0:
        at = cm_rotate_point(va, tw.origin, tw.axis, tanHalfAngle)
        bt = cm_rotate_point(vb, tw.origin, tw.axis, tanHalfAngle)
    dir1 = vcross(vsub(at, tw.origin), tw.axis)
    dir2 = vcross(vsub(bt, tw.origin), tw.axis)
    dir = dir1 if vdot(dir1, dir1) > vdot(dir2, dir2) else dir2
    if tw.angle < 0.0:
        dir = vneg(dir)
    pl1 = pk_from_line(at, bt)
    d1 = pk_pip(pl1, pk_from_ray(vc, dir))
    d2 = pk_pip(pl1, pk_from_ray(vd, dir))
    if (d1 > 0.0 and d2 > 0.0) or (d1 < 0.0 and d2 < 0.0):
        return False, None, None
    pl1 = pk_from_line(vc, vd)
    d1 = pk_pip(pl1, pk_from_ray(at, dir))
    d2 = pk_pip(pl1, pk_from_ray(bt, dir))
    if (d1 > 0.0 and d2 > 0.0) or (d1 < 0.0 and d2 < 0.0):
        return False, None, None
    dir1 = vcross(vsub(vd, vc), dir)
    d = vdot(dir1, vc)
    d1 = vdot(dir1, at) - d
    d2 = vdot(dir1, bt) - d
    if d1 == d2:
        return False, None, None
    collisionPoint = vadd(at, vmul(vsub(bt, at), d1 / (d1 - d2)))
    collisionNormal = vcross(vsub(bt, at), vsub(vd, vc))
    return True, collisionPoint, collisionNormal


# RotateTrmEdgeThroughPolygon (:518-681)
def rotate_trm_edge_through_polygon(tw, poly, trmEdge):
    model = tw.model
    if tw.cfg.cull == 'stock' and tw.isConvex and tw.axisIntersectsTrm:
        if tw.vertices[trmEdge.vertexNum[0]].polygonSide and tw.vertices[trmEdge.vertexNum[1]].polygonSide:
            return
    if not b_intersect(trmEdge.rotationBounds, poly.bounds):
        return
    if b_plane_side(trmEdge.rotationBounds, poly.plane) != CROSS:
        return
    L = tw.log
    for i in range(len(poly.edges)):
        edgeNum = poly.edges[i]
        edge = model.edges[abs(edgeNum)]
        if edge.num in tw.edgeChecked:
            if L is not None: L.append(('EE', trmEdge.num, edge.num, 'model edge already checked (polygon %d)' % poly.num))
            continue
        if edge.internal:
            continue
        v1 = model.vertices[edge.vertexNum[signbit(edgeNum)]]
        v2 = model.vertices[edge.vertexNum[1 - signbit(edgeNum)]]
        bounds = (tuple(min(v1.p[j], v2.p[j]) for j in range(3)), tuple(max(v1.p[j], v2.p[j]) for j in range(3)))
        if not b_intersect(trmEdge.rotationBounds, bounds):
            if L is not None: L.append(('EE', trmEdge.num, edge.num, 'edge bounds apart (polygon %d)' % poly.num))
            continue
        f1 = pk_pip(trmEdge.pl, tw.polygonEdgePlueckerCache[i])
        epsDir = vmul(edge.normal, CM_CLIP_EPSILON + CM_PL_RANGE_EPSILON)
        epsPl = pk_from_line(vadd(model.vertices[edge.vertexNum[0]].p, epsDir), vadd(model.vertices[edge.vertexNum[1]].p, epsDir))
        f2 = pk_pip(trmEdge.pl, epsPl)
        between = (f1 < 0.0 and f2 > 0.0) or (f1 > 0.0 and f2 < 0.0)
        how = 'outside'
        if between:
            ok, startTan, dir = edge_furthest_from_edge(tw, trmEdge.plzaxis, v1.p, v2.p)
            if not ok:
                if L is not None: L.append(('EE', trmEdge.num, edge.num, 'between, furthest fails (polygon %d)' % poly.num))
                continue
            if dir <= 0.0:
                tanHalfAngle = 0.0
                how = 'between, towards'
            elif abs(startTan) >= tw.maxTan:
                if L is not None: L.append(('EE', trmEdge.num, edge.num, 'between, away, furthest beyond the turn (polygon %d)' % poly.num))
                continue
            else:
                ok, tanHalfAngle = rotate_edge_through_edge(tw, trmEdge.plzaxis, vadd(v1.p, epsDir), vadd(v2.p, epsDir), abs(startTan))
                how = 'between, back in'
                if not ok:
                    tanHalfAngle = startTan
                    how = 'between, furthest'
        else:
            epsDir = vmul(edge.normal, CM_CLIP_EPSILON)
            ok, tanHalfAngle = rotate_edge_through_edge(tw, trmEdge.plzaxis, vadd(v1.p, epsDir), vadd(v2.p, epsDir), 0.0)
            if not ok:
                if L is not None: L.append(('EE', trmEdge.num, edge.num, 'outside, no meeting at all (polygon %d) f1 %r f2 %r' % (poly.num, f1, f2)))
                continue
        if abs(tanHalfAngle) >= tw.maxTan:
            if L is not None: L.append(('EE', trmEdge.num, edge.num, '%s: tan %r not below max %r (polygon %d) f1 %r f2 %r' % (how, tanHalfAngle, tw.maxTan, poly.num, f1, f2)))
            continue
        if tw.cfg.etest == 'local' and how != 'between, towards' and how != 'between, furthest':
            # the lines meet at this tangent: on both edges, or not
            ok, collisionPoint, collisionNormal = collision_between_edge_bounds(tw, trmEdge.start, trmEdge.end, vadd(v1.p, epsDir), vadd(v2.p, epsDir), tanHalfAngle)
        else:
            ok, collisionPoint, collisionNormal = collision_between_edge_bounds(tw, trmEdge.start, trmEdge.end, v1.p, v2.p, tanHalfAngle)
        if L is not None: L.append(('EE', trmEdge.num, edge.num, '%s: tan %r, between the edge bounds: %s (polygon %d) f1 %r f2 %r' % (how, tanHalfAngle, ok, poly.num, f1, f2)))
        if not ok:
            if tw.cfg.edge2 == 'stock':
                continue
            taken = False
            if tw.cfg.edge2 == 'real+5x':
                # both later events, each judged where the lines really meet, the earlier one taken: the edge itself,
                # and ( outside the in-between branch ) the second meeting with the epsilon copy on both edges
                cands = []
                minTan = math.nextafter(abs(tanHalfAngle), INF) if tanHalfAngle != 0.0 else 0.0
                for attempt in range(2):
                    ok2, realTan = rotate_edge_through_edge(tw, trmEdge.plzaxis, v1.p, v2.p, minTan)
                    if not ok2 or abs(realTan) >= tw.maxTan:
                        break
                    ok3, cp, cn = collision_between_edge_bounds(tw, trmEdge.start, trmEdge.end, v1.p, v2.p, realTan)
                    if ok3:
                        cands.append((abs(realTan), realTan, cp, cn, ', the edge itself'))
                        break
                    minTan = math.nextafter(abs(realTan), INF)
                if not between:
                    ok2, secondTan = rotate_edge_through_edge(tw, trmEdge.plzaxis, vadd(v1.p, epsDir), vadd(v2.p, epsDir), math.nextafter(abs(tanHalfAngle), INF))
                    if ok2 and abs(secondTan) < tw.maxTan:
                        ok3, cp, cn = collision_between_edge_bounds(tw, trmEdge.start, trmEdge.end, vadd(v1.p, epsDir), vadd(v2.p, epsDir), secondTan)
                        if ok3:
                            cands.append((abs(secondTan), secondTan, cp, cn, ', second meeting on both edges'))
                if not cands:
                    continue
                cands.sort(key=lambda c: c[0])
                tanHalfAngle, collisionPoint, collisionNormal = cands[0][1], cands[0][2], cands[0][3]
                how = how + cands[0][4]
                taken = True
            if tw.cfg.edge2 in ('real', 'real+5a', 'real+5'):
                # the judge's backstop: the lines met the epsilon copy off the edges ( or the pair starts in between ):
                # the trace model edge can still go through the edge itself. Both meetings of the two lines, in order.
                minTan = math.nextafter(abs(tanHalfAngle), INF) if tanHalfAngle != 0.0 else 0.0
                for attempt in range(2):
                    ok2, realTan = rotate_edge_through_edge(tw, trmEdge.plzaxis, v1.p, v2.p, minTan)
                    if not ok2 or abs(realTan) >= tw.maxTan:
                        break
                    ok3, cp, cn = collision_between_edge_bounds(tw, trmEdge.start, trmEdge.end, v1.p, v2.p, realTan)
                    if L is not None: L.append(('EE', trmEdge.num, edge.num, 'the edge itself: tan %r, between the edge bounds: %s' % (realTan, ok3)))
                    if ok3:
                        tanHalfAngle, collisionPoint, collisionNormal = realTan, cp, cn
                        how = how + ', the edge itself'
                        taken = True
                        break
                    minTan = math.nextafter(abs(realTan), INF)
            if not taken:
                if tw.cfg.edge2 in ('real', 'real+5x'):
                    continue
                if tw.cfg.edge2 in ('fix5a', 'real+5a') and between:
                    continue
                ok2, secondTan = rotate_edge_through_edge(tw, trmEdge.plzaxis, vadd(v1.p, epsDir), vadd(v2.p, epsDir),
                                                          math.nextafter(abs(tanHalfAngle), INF))
                if not ok2 or abs(secondTan) >= tw.maxTan:
                    continue
                ok, collisionPoint, collisionNormal = collision_between_edge_bounds(tw, trmEdge.start, trmEdge.end, v1.p, v2.p, secondTan)
                if L is not None: L.append(('EE', trmEdge.num, edge.num, 'second meeting with the epsilon copy: tan %r, between the edge bounds: %s' % (secondTan, ok)))
                if not ok:
                    continue
                tanHalfAngle = secondTan
                how = how + ', second meeting'
        origin = vadd(tw.origin, vmul(tw.axis, vdot(tw.axis, vsub(collisionPoint, tw.origin))))
        dd = vsub(collisionPoint, origin)
        if vdot(dd, dd) < ROTATION_AXIS_EPSILON * ROTATION_AXIS_EPSILON:
            continue
        tw.maxTan = abs(tanHalfAngle)
        tw.contact = ('EDGE', 'trm edge %d on model edge %d (%s)' % (trmEdge.num, edge.num, how), collisionPoint, how)
        if tw.maxTan == 0.0:
            break


# RotateTrmThroughPolygon (:1184-1360)
def rotate_trm_through_polygon(tw, p):
    model = tw.model
    L = tw.log
    if p.num in tw.polyChecked:
        return False
    tw.polyChecked.add(p.num)
    if not b_intersect(tw.bounds, p.bounds):
        if L is not None: L.append(('P', p.num, -1, 'bounds apart'))
        return False
    if tw.isConvex:
        if pl_dist(p.plane, tw.start) < 0.0:
            if tw.axisIntersectsTrm:
                if tw.cfg.cull == 'stock':
                    if L is not None: L.append(('P', p.num, -1, 'culled: centre behind'))
                    return False
    d = b_plane_distance(p.bounds, tw.heartPlane1)
    if abs(d) > tw.maxDistFromHeartPlane1:
        if L is not None: L.append(('P', p.num, -1, 'too far from the heart plane'))
        return False
    side = b_plane_side(tw.bounds, p.plane)
    if side == FRONT:
        if L is not None: L.append(('P', p.num, -1, 'trace bounds in front of the plane'))
        if model.isConvex:
            tw.quickExit = True
            return True
        return False
    if side != CROSS:
        if L is not None: L.append(('P', p.num, -1, 'trace bounds behind the plane'))
        return False
    if L is not None: L.append(('P', p.num, -1, 'tested'))
    for bv in tw.vertices:
        bv.polygonSide = pl_dist(p.plane, bv.p) < 0.0
    tw.polygonEdgePlueckerCache = []
    tw.polygonRotationOriginCache = []
    for edgeNum in p.edges:
        e = model.edges[abs(edgeNum)]
        v = model.vertices[e.vertexNum[signbit(edgeNum)]]
        tw.polygonEdgePlueckerCache.append(pk_from_line(model.vertices[e.vertexNum[0]].p, model.vertices[e.vertexNum[1]].p))
        tw.polygonRotationOriginCache.append(vadd(tw.origin, vmul(tw.axis, vdot(tw.axis, vsub(v.p, tw.origin)))))
    tw.polygonRotationOriginCache.append(tw.polygonRotationOriginCache[0])
    for bv in tw.vertices:
        if bv.used:
            rotate_trm_vertex_through_polygon(tw, p, bv)
    for be in tw.edges[1:]:
        if be.used:
            rotate_trm_edge_through_polygon(tw, p, be)
    for i in range(len(p.edges)):
        edgeNum = p.edges[i]
        e = model.edges[abs(edgeNum)]
        if e.num in tw.edgeChecked:
            continue
        tw.edgeChecked.add(e.num)
        if e.internal:
            continue
        for k in range(2):
            v = model.vertices[e.vertexNum[k ^ signbit(edgeNum)]]
            if v.num in tw.vertChecked:
                continue
            tw.vertChecked.add(v.num)
            if not b_contains(tw.bounds, v.p):
                continue
            rotationOrigin = tw.polygonRotationOriginCache[i + k]
            for bp in tw.polys:
                if bp.used:
                    rotate_vertex_through_trm_polygon(tw, bp, p, v, rotationOrigin)
    return tw.maxTan == 0.0


# idTraceModel::InitBox / SetupBox (TraceModel.cpp:38-169)
BOX_EDGES = [None]
for _i in range(4):
    pass
_e = [None] * 13
for _i in range(4):
    _e[_i + 1] = (_i, (_i + 1) & 3)
    _e[_i + 5] = (4 + _i, 4 + ((_i + 1) & 3))
    _e[_i + 9] = (_i, 4 + _i)
BOX_EDGES = _e
BOX_POLYS = [
    ((-4, -3, -2, -1), (0.0, 0.0, -1.0)),
    ((5, 6, 7, 8), (0.0, 0.0, 1.0)),
    ((1, 10, -5, -9), (0.0, -1.0, 0.0)),
    ((2, 11, -6, -10), (1.0, 0.0, 0.0)),
    ((3, 12, -7, -11), (0.0, 1.0, 0.0)),
    ((4, 9, -8, -12), (-1.0, 0.0, 0.0)),
]
def box_verts(mn, mx):
    b = (mn, mx)
    return [(b[(i ^ (i >> 1)) & 1][0], b[(i >> 1) & 1][1], b[(i >> 2) & 1][2]) for i in range(8)]


def make_box_model(mn, mx, order=None):
    # a box model with the topology of the box trace model: one node, six polygons, edge normals as
    # CalculateEdgeNormals (CollisionModel_load.cpp:558-626) gives them for two users at a right angle: n1 + n2
    m = Obj()
    m.isConvex = False
    m.mn, m.mx = mn, mx
    m.vertices = []
    for i, p in enumerate(box_verts(mn, mx)):
        v = Obj(); v.p = p; v.num = i
        m.vertices.append(v)
    m.edges = [None]
    for i in range(1, 13):
        e = Obj(); e.num = i; e.vertexNum = BOX_EDGES[i]; e.internal = False; e.normal = (0.0, 0.0, 0.0)
        m.edges.append(e)
    m.polys = []
    for i, (edges, n) in enumerate(BOX_POLYS):
        p = Obj(); p.num = i; p.edges = edges
        first = m.edges[abs(edges[0])]
        p.plane = pl_through(n, m.vertices[first.vertexNum[0]].p)
        pts = []
        for en in edges:
            e = m.edges[abs(en)]
            pts.append(m.vertices[e.vertexNum[0]].p); pts.append(m.vertices[e.vertexNum[1]].p)
        p.bounds = (tuple(min(q[j] for q in pts) for j in range(3)), tuple(max(q[j] for q in pts) for j in range(3)))
        m.polys.append(p)
        for en in edges:
            e = m.edges[abs(en)]
            if e.normal == (0.0, 0.0, 0.0):
                e.normal = n
            else:
                dot = vdot(e.normal, n)
                s = 0.5 / (0.5 + 0.5 * dot)
                e.normal = vmul(vadd(e.normal, n), s)
    m.order = order if order is not None else list(range(6))
    return m


def rotation180(model, half, R, start, rorg, axis, angle, cfg, log=None):
    # Rotation180 (:1416-1836) for a box trace model of half extents 'half', axis R (rows), at 'start', model at the
    # origin and not rotated, startAngle 0. Returns the trace work with .fraction.
    tw = Obj()
    tw.cfg = cfg
    tw.model = model
    tw.isConvex = True
    tw.axisIntersectsTrm = False
    tw.quickExit = False
    tw.angle = angle
    tw.maxTan = tw.initialTan = abs(math.tan(math.pi / 360.0 * angle))
    tw.start = start
    tw.axis = axis
    d = vdot(axis, rorg) - vdot(axis, start)
    tw.origin = vsub(rorg, vmul(axis, d))
    endRot = rot_mat(axis, angle)
    vr, vup = normal_vectors(axis)
    tw.matrix = ((vr[0], -vup[0], axis[0]), (vr[1], -vup[1], axis[1]), (vr[2], -vup[2], axis[2]))
    tw.vertices = []
    lv = box_verts(vneg(half), half)
    for i in range(8):
        v = Obj(); v.num = i
        v.p = vadd(vec_mul_mat(lv[i], R), start)
        v.endp = rot_point(v.p, tw.origin, endRot)
        v.rotationOrigin = vadd(tw.origin, vmul(axis, vdot(axis, vsub(v.p, tw.origin))))
        v.rotationBounds = bounds_for_rotation(v.rotationOrigin, axis, v.p, v.endp)
        dd = vsub(v.p, v.rotationOrigin)
        v.used = vdot(dd, dd) > ROTATION_AXIS_EPSILON * ROTATION_AXIS_EPSILON
        v.polygonSide = False
        tw.vertices.append(v)
    tw.end = rot_point(tw.start, tw.origin, endRot)
    tw.edges = [None]
    for i in range(1, 13):
        e = Obj(); e.num = i; e.vertexNum = BOX_EDGES[i]
        a, b = tw.vertices[e.vertexNum[0]], tw.vertices[e.vertexNum[1]]
        e.used = a.used or b.used
        e.start, e.end = a.p, b.p
        e.pl = pk_from_line(e.start, e.end)
        e.plzaxis = pk_from_line(to_z(tw, e.start), to_z(tw, e.end))
        e.rotationBounds = b_union(a.rotationBounds, b.rotationBounds)
        e.bitNum = 0
        tw.edges.append(e)
    tw.polys = []
    tw.bounds = None
    for i, (edges, n) in enumerate(BOX_POLYS):
        p = Obj(); p.num = i; p.edges = edges; p.used = True
        nn = vec_mul_mat(n, R)
        p.plane = pl_through(nn, tw.edges[abs(edges[0])].start)
        rb = None
        for en in edges:
            eb = tw.edges[abs(en)].rotationBounds
            rb = eb if rb is None else b_union(rb, eb)
        p.rotationBounds = rb
        tw.bounds = rb if tw.bounds is None else b_union(tw.bounds, rb)
        tw.polys.append(p)
    if tw.start == tw.origin:
        tw.axisIntersectsTrm = True
    else:
        plaxis = pk_from_ray(tw.origin, tw.axis)
        for p in tw.polys:
            if vdot(pl_normal(p.plane), tw.axis) > 0.0:
                continue
            hit = True
            for en in p.edges:
                e = tw.edges[abs(en)]
                if (e.bitNum & 2) == 0:
                    dd = pk_pip(plaxis, e.pl)
                    e.bitNum = (1 if dd < 0.0 else 0) | 2
                if (e.bitNum ^ signbit(en)) & 1:
                    hit = False
                    break
            if hit:
                tw.axisIntersectsTrm = True
                break
    tw.heartPlane1 = pl_through(axis, tw.start)
    tw.maxDistFromHeartPlane1 = max(abs(pl_dist(tw.heartPlane1, v.p)) for v in tw.vertices) + CM_BOX_EPSILON
    tw.modelVertexRotation = rot_mat(axis, -angle)
    tw.polyChecked, tw.edgeChecked, tw.vertChecked = set(), set(), set()
    tw.contact = None
    tw.log = log
    for pn in model.order:
        if rotate_trm_through_polygon(tw, model.polys[pn]):
            break
    if tw.maxTan == tw.initialTan:
        tw.fraction = 1.0
    else:
        tw.fraction = abs(math.atan(tw.maxTan) * (2.0 * 180.0 / math.pi) / tw.angle)
    return tw


# ---------------------------------------------------------------------------------------------------------------
# the oracle: exact distance between the model box (axis aligned) and the trace model box as turned
# ---------------------------------------------------------------------------------------------------------------

def trm_verts_at(half, R, start, origin, axis, angle):
    m = rot_mat(axis, angle)
    return [rot_point(vadd(vec_mul_mat(p, R), start), origin, m) for p in box_verts(vneg(half), half)]


def seg_seg_dist2(p1, q1, p2, q2):
    d1 = vsub(q1, p1); d2 = vsub(q2, p2); r = vsub(p1, p2)
    a = vdot(d1, d1); e = vdot(d2, d2); f = vdot(d2, r)
    EPS = 1e-12
    if a <= EPS and e <= EPS:
        return vdot(r, r)
    if a <= EPS:
        s = 0.0
        t = min(max(f / e, 0.0), 1.0)
    else:
        c = vdot(d1, r)
        if e <= EPS:
            t = 0.0
            s = min(max(-c / a, 0.0), 1.0)
        else:
            b = vdot(d1, d2)
            denom = a * e - b * b
            s = min(max((b * f - c * e) / denom, 0.0), 1.0) if denom > EPS else 0.0
            t = (b * s + f) / e
            if t < 0.0:
                t = 0.0
                s = min(max(-c / a, 0.0), 1.0)
            elif t > 1.0:
                t = 1.0
                s = min(max((b - c) / a, 0.0), 1.0)
    c1 = vadd(p1, vmul(d1, s)); c2 = vadd(p2, vmul(d2, t))
    dd = vsub(c1, c2)
    return vdot(dd, dd)


def box_box(mn, mx, tv, half):
    # returns ( overlap, distance ): overlap by the 15 separating axes; distance exact when apart
    mv = box_verts(mn, mx)
    ax = vnorm(vsub(tv[1], tv[0])); ay = vnorm(vsub(tv[3], tv[0])); az = vnorm(vsub(tv[4], tv[0]))
    axes = [(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), ax, ay, az]
    for u in ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)):
        for w in (ax, ay, az):
            c = vcross(u, w)
            l = vlen(c)
            if l > 1e-9:
                axes.append(vmul(c, 1.0 / l))
    sep = -INF
    for u in axes:
        a0 = min(vdot(u, p) for p in mv); a1 = max(vdot(u, p) for p in mv)
        b0 = min(vdot(u, p) for p in tv); b1 = max(vdot(u, p) for p in tv)
        g = max(b0 - a1, a0 - b1)
        if g > sep:
            sep = g
    if sep <= 0.0:
        return True, sep
    best = INF
    # trm vertices against the model box
    for p in tv:
        q = tuple(min(max(p[i], mn[i]), mx[i]) for i in range(3))
        dd = vsub(p, q)
        best = min(best, vdot(dd, dd))
    # model vertices against the trm box
    c = vmul(vadd(tv[0], tv[6]), 0.5)
    for p in mv:
        r = vsub(p, c)
        l = (vdot(r, ax), vdot(r, ay), vdot(r, az))
        dd = tuple(l[i] - min(max(l[i], -half[i]), half[i]) for i in range(3))
        best = min(best, vdot(dd, dd))
    for i in range(1, 13):
        a, b = mv[BOX_EDGES[i][0]], mv[BOX_EDGES[i][1]]
        for j in range(1, 13):
            best = min(best, seg_seg_dist2(a, b, tv[BOX_EDGES[j][0]], tv[BOX_EDGES[j][1]]))
    return False, math.sqrt(best)
