# gltf_skin_check.py - judge, phase 7, batch 3 ( sk's F8 / fix-6 ).
# The skinning formulas as the engine applies them, against the glTF specification, for a two-joint skin:
#   spec      v' = G * sum_j w_j * W_j(anim) * IBM_j * v
#   old       v' = sum_j w_j * A_j * rigid( G * W_j(rest) )^-1 * [ sum_k w_k * G * W_k(rest) * IBM_k * v ]      ( ref, Model_gltf.cpp:1865-1882, :1966, :1254-1266 )
#   fix-6     v' = sum_j w_j * A_j * ( S * IBM_j * G^-1 ) * ( G * v )                                             ( sk's fix-6.diff )
#   kept      v' = sum_j w_j * A_j * rigid( G * W_j(rest) )^-1 * ( G * W_j(rest) * IBM_j ) * v                    ( the judge's form )
# with A_j = rigid( G * W_j(anim) ), rigid() = OrthonormalizeToRigidJointMat ( rotation made orthonormal, translation kept ),
# G = rotation * uniform import scale S. Joints may sit under a node with a uniform scale ( an armature object scaled
# 0.01 is the usual case ), and the rest pose may or may not be the bind pose.
import math, random

def mm(a, b): return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]
def mv(a, v): return [sum(a[i][k] * v[k] for k in range(4)) for i in range(4)]
def ident(): return [[1.0 if i == j else 0.0 for j in range(4)] for i in range(4)]
def trans(x, y, z):
    m = ident(); m[0][3], m[1][3], m[2][3] = x, y, z; return m
def scale(s):
    m = ident(); m[0][0] = m[1][1] = m[2][2] = s; return m
def rot(axis, deg):
    a = math.radians(deg); c, s = math.cos(a), math.sin(a)
    x, y, z = axis
    l = math.sqrt(x * x + y * y + z * z); x, y, z = x / l, y / l, z / l
    m = ident()
    m[0][0] = c + x * x * (1 - c); m[0][1] = x * y * (1 - c) - z * s; m[0][2] = x * z * (1 - c) + y * s
    m[1][0] = y * x * (1 - c) + z * s; m[1][1] = c + y * y * (1 - c); m[1][2] = y * z * (1 - c) - x * s
    m[2][0] = z * x * (1 - c) - y * s; m[2][1] = z * y * (1 - c) + x * s; m[2][2] = c + z * z * (1 - c)
    return m
def inv(m):
    # general 4x4 affine inverse ( last row 0 0 0 1 )
    a = [row[:3] for row in m[:3]]
    det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    c = [[0.0] * 3 for i in range(3)]
    c[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det; c[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det; c[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det
    c[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det; c[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det; c[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det
    c[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det; c[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det; c[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det
    r = ident()
    for i in range(3):
        for j in range(3):
            r[i][j] = c[i][j]
        r[i][3] = -sum(c[i][k] * m[k][3] for k in range(3))
    return r
def rigid(m):
    # OrthonormalizeToRigidJointMat ( Model_gltf.cpp:305-342 )
    c0 = [m[0][0], m[1][0], m[2][0]]; c1 = [m[0][1], m[1][1], m[2][1]]
    l0 = math.sqrt(sum(x * x for x in c0)); e0 = [x / l0 for x in c0]
    d = sum(e0[i] * c1[i] for i in range(3)); o1 = [c1[i] - e0[i] * d for i in range(3)]
    l1 = math.sqrt(sum(x * x for x in o1)); e1 = [x / l1 for x in o1]
    e2 = [e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0]]
    r = ident()
    for i in range(3):
        r[i][0], r[i][1], r[i][2], r[i][3] = e0[i], e1[i], e2[i], m[i][3]
    return r
def wsum(ws, ms):
    r = [[0.0] * 4 for i in range(4)]
    for w, m in zip(ws, ms):
        for i in range(4):
            for j in range(4):
                r[i][j] += w * m[i][j]
    r[3] = [0.0, 0.0, 0.0, 1.0]
    return r
def dist(a, b): return math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(3)))

S = 39.37                     # an import scale ( metres to inches ), any value
G = mm(rot((1, 1, 1), 120.0), scale(S))
Ginv = inv(G)

def run(arm_scale, rest_is_bind, label):
    rnd = random.Random(3)
    A = scale(arm_scale)                                          # the armature node
    # two joints under it: bind pose, rest pose ( the file's node transforms ), an animated pose
    bind0 = mm(trans(0.1, 0.0, 0.2), rot((0, 0, 1), 10.0)); bind1 = mm(trans(0.0, 0.6, 0.0), rot((1, 0, 0), -15.0))
    if rest_is_bind:
        rest0, rest1 = bind0, bind1
    else:
        rest0 = bind0; rest1 = mm(trans(0.0, 0.6, 0.0), rot((1, 0, 0), 15.0))      # joint 1 turned 30 degrees in the rest pose
    anim0 = mm(trans(0.3, 0.1, 0.2), rot((0, 1, 0), 25.0)); anim1 = mm(trans(0.0, 0.6, 0.0), rot((1, 0, 0), 40.0))
    def world(l0, l1):
        w0 = mm(A, [[x / 1.0 for x in r] for r in mm(scale(1.0), l0)])
        # translations are in the armature's own units: divide them so that the model has the same size for every scale
        l0s = [r[:] for r in l0]; l1s = [r[:] for r in l1]
        for m in (l0s, l1s):
            for i in range(3):
                m[i][3] /= arm_scale
        w0 = mm(A, l0s); w1 = mm(w0, l1s)
        return [w0, w1]
    Wb = world(bind0, bind1); Wr = world(rest0, rest1); Wa = world(anim0, anim1)
    IBM = [inv(Wb[0]), inv(Wb[1])]
    worst = {'old': 0.0, 'fix-6': 0.0, 'kept': 0.0}
    worst_rest = {'old': 0.0, 'fix-6': 0.0, 'kept': 0.0}
    for pose, Wp, acc in (('anim', Wa, worst), ('rest', Wr, worst_rest)):
        Ap = [rigid(mm(G, Wp[0])), rigid(mm(G, Wp[1]))]
        Rr = [rigid(mm(G, Wr[0])), rigid(mm(G, Wr[1]))]
        for n in range(200):
            v = [rnd.uniform(-0.3, 0.3), rnd.uniform(0.0, 1.2), rnd.uniform(-0.3, 0.3), 1.0]
            w1 = rnd.uniform(0.0, 1.0); ws = [1.0 - w1, w1]
            spec = mv(G, mv(wsum(ws, [mm(Wp[0], IBM[0]), mm(Wp[1], IBM[1])]), v))
            baked_old = mv(wsum(ws, [mm(G, mm(Wr[0], IBM[0])), mm(G, mm(Wr[1], IBM[1]))]), v)
            old = mv(wsum(ws, [mm(Ap[0], inv(Rr[0])), mm(Ap[1], inv(Rr[1]))]), baked_old)
            gv = mv(G, v)
            fix6 = mv(wsum(ws, [mm(Ap[0], mm(scale(S), mm(IBM[0], Ginv))), mm(Ap[1], mm(scale(S), mm(IBM[1], Ginv)))]), gv)
            kept = mv(wsum(ws, [mm(Ap[j], mm(inv(Rr[j]), mm(G, mm(Wr[j], mm(IBM[j], Ginv))))) for j in range(2)]), gv)
            acc['old'] = max(acc['old'], dist(old, spec)); acc['fix-6'] = max(acc['fix-6'], dist(fix6, spec)); acc['kept'] = max(acc['kept'], dist(kept, spec))
    print('%-46s largest distance from the specification, in engine units ( model about %.0f tall )' % (label, 1.2 * S))
    for k in ('old', 'fix-6', 'kept'):
        print('      %-6s animated pose %10.4f   rest pose %10.4f' % (k, worst[k], worst_rest[k]))

run(1.0, True, 'joints unscaled, rest pose = bind pose')
run(1.0, False, 'joints unscaled, rest pose turned 30 degrees')
run(0.01, True, 'armature scaled 0.01, rest pose = bind pose')
run(0.01, False, 'armature scaled 0.01, rest pose turned')
run(2.0, True, 'armature scaled 2, rest pose = bind pose')
