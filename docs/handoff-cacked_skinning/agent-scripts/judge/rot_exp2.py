# rot_exp2.py - judge, phase 7, batch 2: random box-on-box rotations through rotport.py, each change judged by an
# oracle (15-axis overlap and exact distance at sampled angles).
#
# A case is two rotations. The first (stock code) turns a box until it stops on the model box: that stop is a pose the
# engine itself would leave a body in (a feature 0.25 from the model). The second, from that pose, is the one judged:
# about the body's own centre (the domain of the culls of fix-3) or about a point outside it.
#
# usage: rot_exp2.py [cases] [seed] [mode]      mode: chain (default) | apart
import math, random, sys, time
from rotport import *

N = int(sys.argv[1]) if len(sys.argv) > 1 else 300
SEED = int(sys.argv[2]) if len(sys.argv) > 2 else 1
MODE = sys.argv[3] if len(sys.argv) > 3 else 'chain'
VERBOSE = int(sys.argv[4]) if len(sys.argv) > 4 else 6

CFGS = [
    ('stock', Cfg()),
    ('fix-3', Cfg(cull='none')),
    ('fix-5', Cfg(edge2='fix5')),
    ('fix-6', Cfg(furthest='fix6')),
    ('fix-2', Cfg(root='fix2')),
    ('cm all (2,3,5,6)', Cfg(root='fix2', cull='none', furthest='fix6', edge2='fix5')),
    ('exact culls', Cfg(cull='exact')),
    ('exact + 2,6', Cfg(root='fix2', cull='exact', furthest='fix6')),
    ('exact + 2,5,6', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='fix5')),
    ('exact + 2,5a,6', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='fix5a')),
    ('edge itself', Cfg(edge2='real')),
    ('exact+2,6+itself', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real')),
    ('exact+2,6+itself+5', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real+5')),
    ('both backstops', Cfg(edge2='real', vtest='backstop')),
    ('exact+2,6+both', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real', vtest='backstop')),
    ('exact+2,6+both+5', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real+5', vtest='backstop')),
    ('exact+2,6+both+5x', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real+5x', vtest='backstop')),
    ('local vertex', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real', vtest='local')),
    ('local vertex+edge', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='real', vtest='local', etest='local')),
]

def mat_mul(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))

def rand_unit(rnd):
    while True:
        v = (rnd.uniform(-1, 1), rnd.uniform(-1, 1), rnd.uniform(-1, 1))
        l = vlen(v)
        if 0.1 < l <= 1.0:
            return vmul(v, 1.0 / l)

def dist_at(model, half, R, start, origin, axis, a):
    ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, start, origin, axis, a), half)
    return (ov, d)

def proj_origin(rorg, axis, start):
    return vsub(rorg, vmul(axis, vdot(axis, rorg) - vdot(axis, start)))

def profile(model, half, R, start, rorg, axis, angle, step=0.125):
    # sampled true motion: list of ( angle, overlap, distance or separation )
    origin = proj_origin(rorg, axis, start)
    n = max(8, int(math.ceil(abs(angle) / step)))
    out = []
    for i in range(n + 1):
        a = angle * i / n
        ov, d = dist_at(model, half, R, start, origin, axis, a)
        out.append((abs(a), ov, d))
    return out

def judge(prof, f, angle):
    # prof: the true motion; f: the fraction the code returned. Returns a set of faults.
    s = f * abs(angle)
    faults = set()
    # went in: an overlap deeper than 0.002 at an angle the code allowed
    for a, ov, d in prof:
        if a <= s + 1e-9 and ov and d < -0.002:
            faults.add('IN')
            break
    if f < 1.0:
        # the true distance at the stop and after it
        after = [(a, ov, d) for a, ov, d in prof if a >= s - 1e-9]
        ds = None
        # nearest sample at or after the stop
        if after:
            ds = 0.0 if after[0][1] else after[0][2]
        if ds is not None and ds > 0.40:
            faults.add('FAR')
        # free: over the next 2 degrees the distance never falls below the stop's by more than 0.005
        nxt = [(0.0 if ov else d) for a, ov, d in after if a <= s + 2.0]
        if ds is not None and len(nxt) >= 4 and min(nxt) >= ds - 0.005 and ds >= 0.2:
            faults.add('STICK')
    return faults

OUT = 'rot_exp2_%s_s%d%s.txt' % (MODE, SEED, sys.argv[5] if len(sys.argv) > 5 else '')
rnd = random.Random(SEED)
t0 = time.time()
count = 0
tried = 0
stat = {name: {'IN': 0, 'FAR': 0, 'STICK': 0, 'sooner': 0, 'later': 0, 'fixed': 0, 'broke': 0, 'letin': 0, 'freed': 0} for name, _ in CFGS}
examples = {name: [] for name, _ in CFGS}
how_count = {}

def report(fh):
    def P(*a):
        print(*a, file=fh)
    P('mode %s, seed %d: %d cases (%d drawn), %.0f s' % (MODE, SEED, count, tried, time.time() - t0))
    P('%-20s %5s %5s %6s | against stock: %7s %6s %6s %6s %6s %6s' % ('change', 'IN', 'FAR', 'STICK', 'sooner', 'later', 'fixed', 'broke', 'letin', 'freed'))
    for name, _ in CFGS:
        st = stat[name]
        P('%-20s %5d %5d %6d |                %7d %6d %6d %6d %6d %6d' % (name, st['IN'], st['FAR'], st['STICK'], st['sooner'], st['later'], st['fixed'], st['broke'], st['letin'], st['freed']))
    P()
    P('IN: the code let the body turn into the model (deeper than 0.002). FAR: it stopped with nothing within 0.40.')
    P('STICK: it stopped and over the next 2 degrees the true distance never falls. fixed: stock IN, this one not.')
    P('broke: stock without fault, this one stops sooner and is FAR or STICK at its stop.')
    P('letin: stock not IN, this one IN. freed: stock FAR or STICK, this one goes further and is not IN.')
    P()
    for k in sorted(how_count, key=lambda k: (k[0], str(k[1]))):
        P('  %-20s %-28s %d' % (k[0], k[1], how_count[k]))
    for name, _ in CFGS:
        for ex in examples[name]:
            (cn, own, angle, f0, f, faults, c, mh, half, R2, start2, rorg, axis, order) = ex
            P()
            P('%s, case %d (%s axis), angle %.4f: stock %.6f, this %.6f %s: %s' % (name, cn, 'own' if own else 'outer', angle, f0, f, faults, c))
            P('   model half %r order %r' % (tuple(round(x, 6) for x in mh), order))
            P('   trm half %r start %r' % (tuple(round(x, 6) for x in half), tuple(round(x, 6) for x in start2)))
            P('   trm axis %r' % (tuple(tuple(round(x, 9) for x in r) for r in R2),))
            P('   rotation origin %r axis %r' % (tuple(round(x, 6) for x in rorg), tuple(round(x, 9) for x in axis)))

while count < N:
    tried += 1
    mh = (rnd.uniform(4, 40), rnd.uniform(4, 40), rnd.uniform(4, 40))
    model = make_box_model(vneg(mh), mh, rnd.sample(range(6), 6))
    half = (rnd.uniform(0.5, 12), rnd.uniform(0.5, 12), rnd.uniform(0.5, 12))
    R = rot_mat(rand_unit(rnd), rnd.uniform(-180, 180))
    u = rand_unit(rnd)
    if MODE == 'ledge':
        # the family of F6: a tall box beside the model, its centre a little below the model's top plane, leaning
        # any way up to 35 degrees, turned about its own centre
        mh = (rnd.uniform(8, 40), rnd.uniform(8, 40), rnd.uniform(8, 40))
        model = make_box_model(vneg(mh), mh, rnd.sample(range(6), 6))
        half = (rnd.uniform(0.5, 6), rnd.uniform(0.5, 6), rnd.uniform(4, 14))
        R = rot_mat(rand_unit(rnd), rnd.uniform(-35, 35))
        cz = mh[2] - rnd.uniform(0.0, 3.0)
        cy = rnd.uniform(-0.6 * mh[1], 0.6 * mh[1])
        gap = rnd.choice([rnd.uniform(0.2501, 0.5), rnd.uniform(0.5, 3.0)])
        lo, hi = mh[0] - 5.0, mh[0] + 60.0
        for it in range(60):
            mid = 0.5 * (lo + hi)
            ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, (mid, cy, cz), (0, 0, 0), (0, 0, 1), 0.0), half)
            if ov or d < gap:
                lo = mid
            else:
                hi = mid
        start2, R2 = (hi, cy, cz), R
        axis = rand_unit(rnd)
        own = True
        rorg = start2
        angle = rnd.choice([-1, 1]) * rnd.uniform(2.0, 60.0)
    # place the body apart along u
    lo, hi = 0.0, 200.0
    gap = rnd.uniform(0.6, 6.0) if MODE == 'chain' else rnd.choice([rnd.uniform(0.2501, 0.6), rnd.uniform(0.6, 3.0), rnd.uniform(3.0, 20.0)])
    for it in range(60):
        mid = 0.5 * (lo + hi)
        ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, vmul(u, mid), (0, 0, 0), (0, 0, 1), 0.0), half)
        if ov or d < gap:
            lo = mid
        else:
            hi = mid
    start = vmul(u, hi)
    if MODE == 'ledge':
        pass
    elif MODE == 'chain':
        # first rotation, stock: turn until it stops on the model
        axis1 = rand_unit(rnd)
        rorg1 = vadd(start, vmul(rand_unit(rnd), rnd.uniform(0.0, 25.0))) if rnd.random() < 0.6 else start
        ang1 = rnd.choice([-1, 1]) * rnd.uniform(5.0, 120.0)
        tw1 = rotation180(model, half, R, start, rorg1, axis1, ang1, Cfg())
        if tw1.fraction >= 1.0 or tw1.fraction <= 0.0:
            continue
        o1 = proj_origin(rorg1, axis1, start)
        M = rot_mat(axis1, ang1 * tw1.fraction)
        start2 = rot_point(start, o1, M)
        R2 = mat_mul(R, M)
        ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R2, start2, (0, 0, 0), (0, 0, 1), 0.0), half)
        if ov or d < 0.2499 or d > 0.36:
            continue    # the first stop was not a clean one; leave it out
    else:
        start2, R2 = start, R
    if MODE != 'ledge':
        axis = rand_unit(rnd)
        own = rnd.random() < 0.7
        rorg = start2 if own else vadd(start2, vmul(rand_unit(rnd), rnd.uniform(1.0, 30.0)))
        angle = rnd.choice([-1, 1]) * rnd.choice([rnd.uniform(0.5, 15.0), rnd.uniform(0.5, 15.0), rnd.uniform(15.0, 90.0)])
        if MODE == 'big':
            angle = rnd.choice([-1, 1]) * rnd.uniform(90.0, 175.0)      # the turns of cm's F8 cases ( 130 and 141 degrees in one call )
    prof = profile(model, half, R2, start2, rorg, axis, angle)
    count += 1
    res = {}
    for name, cfg in CFGS:
        tw = rotation180(model, half, R2, start2, rorg, axis, angle, cfg)
        res[name] = (tw.fraction, judge(prof, tw.fraction, angle), tw.contact[1] if tw.contact else '-', tw.contact[3] if tw.contact else None)
    f0, faults0, c0, h0 = res['stock']
    for name, cfg in CFGS:
        f, faults, c, h = res[name]
        st = stat[name]
        for k in faults:
            st[k] += 1
        if f < f0 - 1e-6:
            st['sooner'] += 1
        if f > f0 + 1e-6:
            st['later'] += 1
        if 'IN' in faults0 and 'IN' not in faults:
            st['fixed'] += 1
            how_count[(name, 'fixed by: ' + str(h))] = how_count.get((name, 'fixed by: ' + str(h)), 0) + 1
            if name in ('fix-3', 'fix-5', 'exact culls', 'edge itself', 'both backstops') and len(examples[name]) < VERBOSE:
                examples[name].append((count, own, angle, f0, f, sorted(faults) + ['FIXED; stock: ' + c0], c, mh, half, R2, start2, rorg, axis, model.order))
        if name == 'stock' and 'IN' in faults:
            first = [a for a, ov, d in prof if ov and d < -0.002]
            if len(examples[name]) < 3 * VERBOSE:
                examples[name].append((count, own, angle, f0, f, sorted(faults) + ['first overlap at %.3f of %.3f' % (first[0], abs(angle))], c, mh, half, R2, start2, rorg, axis, model.order))
        if name in ('cm all (2,3,5,6)', 'exact+2,6+both', 'local vertex+edge') and 'IN' in faults:
            first = [a for a, ov, d in prof if ov and d < -0.002]
            if len(examples[name]) < 3 * VERBOSE:
                examples[name].append((count, own, angle, f0, f, sorted(faults) + ['STILL IN; first overlap at %.3f of %.3f' % (first[0], abs(angle))], c, mh, half, R2, start2, rorg, axis, model.order))
        # broke: stock was right (no fault), this one stops sooner and is itself at fault (far or free at its stop)
        if not faults0 and f < f0 - 1e-6 and (faults & {'FAR', 'STICK'}):
            st['broke'] += 1
            how_count[(name, h)] = how_count.get((name, h), 0) + 1
            if len(examples[name]) < VERBOSE:
                examples[name].append((count, own, angle, f0, f, sorted(faults), c, mh, half, R2, start2, rorg, axis, model.order))
        if 'IN' in faults and 'IN' not in faults0:
            st['letin'] += 1
            how_count[(name, 'NEW IN, stock: ' + str(h0))] = how_count.get((name, 'NEW IN, stock: ' + str(h0)), 0) + 1
            if len(examples[name]) < VERBOSE:
                examples[name].append((count, own, angle, f0, f, sorted(faults) + ['stock: ' + c0], c, mh, half, R2, start2, rorg, axis, model.order))
        # freed: stock stopped FAR or STICK, this one goes further without going in
        if (faults0 & {'FAR', 'STICK'}) and f > f0 + 1e-6 and 'IN' not in faults:
            st['freed'] += 1
            how_count[(name, 'freed, stock: ' + str(h0))] = how_count.get((name, 'freed, stock: ' + str(h0)), 0) + 1
            if name == 'exact culls' and len(examples[name]) < VERBOSE:
                examples[name].append((count, own, angle, f0, f, sorted(faults) + ['FREED; stock: ' + c0], c, mh, half, R2, start2, rorg, axis, model.order))
    if count % 250 == 0:
        with open(OUT, 'w', encoding='utf-8') as fh:
            report(fh)


with open(OUT, 'w', encoding='utf-8') as fh:
    report(fh)
report(sys.stdout)
