# rot_diag.py - judge, phase 7, batch 2: one case of rot_exp2.py looked at closely: the true motion, which features
# first go into each other, and what the code decided for them (rotport.py with its decision log).
import math, sys
from rotport import *

CASES = {
    # ledge, seed 5, case 32: every variant lets the body in
    'ledge32': dict(mh=(32.800334, 21.731885, 15.132805), order=[5, 3, 1, 4, 0, 2],
                    half=(3.154962, 5.373088, 6.972816), start=(37.80962, -3.317064, 13.584323),
                    R=((0.952453272, -0.266536721, 0.14761755), (0.28352753, 0.952735815, -0.109117396), (-0.111556734, 0.14578286, 0.983006843)),
                    rorg=(37.80962, -3.317064, 13.584323), axis=(-0.657287083, 0.518069145, 0.547337237), angle=40.9617),
    # chain, seed 1, case 1638: fix-5's second meeting stops sooner than stock, nothing within 0.40
    'chain1638': dict(mh=(37.888771, 18.496845, 17.701541), order=[2, 5, 4, 3, 1, 0],
                      half=(10.18797, 9.747591, 10.937198), start=(-51.221608, 0.27047, -6.621418),
                      R=((0.972212571, -0.065512775, 0.224746064), (0.078606653, 0.995660725, -0.049806784), (-0.220507848, 0.066089317, 0.973143613)),
                      rorg=(-51.221608, 0.27047, -6.621418), axis=(-0.16322899, -0.537476836, -0.827330011), angle=87.6738),
    # chain, seed 1, case 315: with the exact culls a trm vertex stops on a polygon stock had culled; nothing within 0.40
    'chain315': dict(mh=(14.790848, 17.971611, 15.777124), order=[0, 2, 3, 4, 5, 1],
                     half=(3.43797, 7.645617, 10.801366), start=(-13.159127, 10.070257, -27.348278),
                     R=((0.983870701, 0.178662699, 0.008836452), (-0.178849819, 0.981574205, 0.067266793), (0.003344434, -0.067762224, 0.997695893)),
                     rorg=(-13.159127, 10.070257, -27.348278), axis=(-0.987106321, 0.156781042, 0.032261694), angle=-5.8483),
    'chain983': dict(mh=(31.350625, 18.086985, 22.656653), order=[1, 4, 3, 0, 5, 2],
                     half=(7.269085, 5.706004, 3.68887), start=(24.12006, 7.858767, 29.349351),
                     R=((0.937843548, 0.207170945, 0.278441517), (-0.166619373, 0.972553678, -0.162410984), (-0.304446159, 0.105922343, 0.946621885)),
                     rorg=(24.12006, 7.858767, 29.349351), axis=(-0.045257125, 0.73600415, -0.67546257), angle=-41.5325),
    'chain105': dict(mh=(11.492119, 33.655066, 14.818139), order=[4, 3, 5, 0, 1, 2],
                     half=(7.633247, 4.439049, 11.433466), start=(2.862676, -8.099025, 27.881161),
                     R=((0.977041221, -0.141413397, 0.159350881), (0.155186247, 0.984838454, -0.077527082), (-0.145971507, 0.10047622, 0.98417318)),
                     rorg=(-0.261572, -13.518348, 27.992687), axis=(-0.1038119, 0.523551692, -0.845645738), angle=73.2648),
    'chain581': dict(mh=(5.071878, 19.573033, 21.336094), order=[0, 1, 4, 5, 3, 2],
                     half=(11.194204, 0.600405, 1.385531), start=(1.344955, -23.977831, 26.00127),
                     R=((0.109547833, -0.941952421, 0.317371877), (0.269283125, -0.279228599, -0.921693001), (0.956810259, 0.186432362, 0.223063003)),
                     rorg=(8.388888, -16.692817, 40.993776), axis=(-0.237204783, 0.02872097, -0.971035013), angle=89.2814),
    'apart1833': dict(mh=(37.416315, 20.528146, 14.25124), order=[3, 1, 5, 4, 2, 0],
                      half=(8.025017, 8.573667, 10.793879), start=(32.586922, -31.290525, -22.110829),
                      R=((0.03638398, -0.15139397, 0.987803661), (0.989956047, 0.140586352, -0.014916542), (-0.136613439, 0.97842493, 0.154988467)),
                      rorg=(35.053827, -31.608365, -21.712268), axis=(-0.514066822, -0.024322784, -0.857405216), angle=14.5702),
}

def seg_tri_hits(a, b, quad):
    # does segment a-b pass through the convex quad (4 points in order)? returns the parameter or None
    n = vcross(vsub(quad[1], quad[0]), vsub(quad[2], quad[0]))
    da = vdot(n, vsub(a, quad[0])); db = vdot(n, vsub(b, quad[0]))
    if (da > 0) == (db > 0):
        return None
    t = da / (da - db)
    p = vadd(a, vmul(vsub(b, a), t))
    for i in range(4):
        e = vsub(quad[(i + 1) % 4], quad[i])
        if vdot(vcross(e, vsub(p, quad[i])), n) < 0:
            return None
    return t

def poly_points(verts, edges):
    pts = []
    for en in edges:
        e = BOX_EDGES[abs(en)]
        pts.append(verts[e[1] if en < 0 else e[0]])
    return pts

def features_in(model, tv, half):
    out = []
    mv = [v.p for v in model.vertices]
    for i, p in enumerate(tv):
        if all(model.mn[k] < p[k] < model.mx[k] for k in range(3)):
            out.append('trm vertex %d inside the model' % i)
    ax = vnorm(vsub(tv[1], tv[0])); ay = vnorm(vsub(tv[3], tv[0])); az = vnorm(vsub(tv[4], tv[0]))
    c = vmul(vadd(tv[0], tv[6]), 0.5)
    for i, p in enumerate(mv):
        r = vsub(p, c)
        l = (vdot(r, ax), vdot(r, ay), vdot(r, az))
        if all(abs(l[k]) < half[k] for k in range(3)):
            out.append('model vertex %d inside the trm' % i)
    for i in range(1, 13):
        a, b = tv[BOX_EDGES[i][0]], tv[BOX_EDGES[i][1]]
        for pn, (edges, n) in enumerate(BOX_POLYS):
            if seg_tri_hits(a, b, poly_points(mv, edges)) is not None:
                out.append('trm edge %d through model polygon %d' % (i, pn))
    for i in range(1, 13):
        a, b = mv[BOX_EDGES[i][0]], mv[BOX_EDGES[i][1]]
        for pn, (edges, n) in enumerate(BOX_POLYS):
            if seg_tri_hits(a, b, poly_points(tv, edges)) is not None:
                out.append('model edge %d through trm polygon %d' % (i, pn))
    return out

name = sys.argv[1]
which = sys.argv[2] if len(sys.argv) > 2 else 'stock'
want = sys.argv[3:]      # filters for the log, e.g. EE:2:4  TV:4:5
c = CASES[name]
model = make_box_model(vneg(c['mh']), c['mh'], c['order'])
half, R, start, rorg, axis, angle = c['half'], c['R'], c['start'], c['rorg'], c['axis'], c['angle']
origin = vsub(rorg, vmul(axis, vdot(axis, rorg) - vdot(axis, start)))
cfgs = {
    'stock': Cfg(),
    'fix3': Cfg(cull='none'),
    'fix5': Cfg(edge2='fix5'),
    'cm': Cfg(root='fix2', cull='none', furthest='fix6', edge2='fix5'),
    'exact': Cfg(cull='exact'),
    'exactall': Cfg(root='fix2', cull='exact', furthest='fix6', edge2='fix5a'),
    'real': Cfg(edge2='real'),
    'best': Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real'),
    'both': Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real', vtest='backstop'),
    'local': Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real', vtest='local', etest='local'),
}
print('case %s, angle %.4f' % (name, angle))
# the true motion
n = 800
first = None
prev = None
for i in range(n + 1):
    a = angle * i / n
    tv = trm_verts_at(half, R, start, origin, axis, a)
    ov, d = box_box(model.mn, model.mx, tv, half)
    if i % 40 == 0 or (ov and first is None):
        print('   at %8.3f deg (fraction %.4f): %s %.4f' % (a, i / n, 'OVERLAP' if ov else 'apart  ', d))
    if ov and d < -0.002 and first is None:
        first = a
        # a little further in, name the features
        tv2 = trm_verts_at(half, R, start, origin, axis, angle * (i + 4) / n)
        print('   first overlap at %.3f deg; at %.3f:' % (a, angle * (i + 4) / n))
        for s in features_in(model, tv2, half):
            print('      ' + s)
log = []
tw = rotation180(model, half, R, start, rorg, axis, angle, cfgs[which], log)
print('%s: fraction %.6f (%.3f deg), contact %s' % (which, tw.fraction, tw.fraction * angle, tw.contact[1] if tw.contact else '-'))
print('   axis through the trm: %s; maxTan at the end %r' % (tw.axisIntersectsTrm, tw.maxTan))
for kind, a, b, text in log:
    key = '%s:%d:%d' % (kind, a, b)
    if not want or any(key.startswith(w) or (w.endswith(':') and key.startswith(w)) for w in want) or kind == 'P':
        print('   %-3s %2d %2d  %s' % (kind, a, b, text))
