# rot_exp3.py - judge, phase 7, batch 2: the family fix-3 was written for (F6), drawn on purpose.
# A long box leaning over the model's top from beside it, its centre a little below the top plane, turned about its own
# centre. Stock culls the top polygon ( centre behind its plane ) and every vertex and edge behind a plane.
# Question: wherever fix-3 ( no culls ) stops a body that stock lets into the model, do the exact culls stop it too?
#
# usage: rot_exp3.py [cases] [seed]
import math, random, sys, time
from rotport import *

def mat_mul(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))

def rand_unit(rnd):
    while True:
        v = (rnd.uniform(-1, 1), rnd.uniform(-1, 1), rnd.uniform(-1, 1))
        l = vlen(v)
        if 0.1 < l <= 1.0:
            return vmul(v, 1.0 / l)

def profile(model, half, R, start, rorg, axis, angle, step=0.125):
    origin = vsub(rorg, vmul(axis, vdot(axis, rorg) - vdot(axis, start)))
    n = max(8, int(math.ceil(abs(angle) / step)))
    out = []
    for i in range(n + 1):
        a = angle * i / n
        ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, start, origin, axis, a), half)
        out.append((abs(a), ov, d))
    return out

def judge(prof, f, angle):
    # as in rot_exp2.py
    s = f * abs(angle)
    faults = set()
    for a, ov, d in prof:
        if a <= s + 1e-9 and ov and d < -0.002:
            faults.add('IN')
            break
    if f < 1.0:
        after = [(a, ov, d) for a, ov, d in prof if a >= s - 1e-9]
        ds = None
        if after:
            ds = 0.0 if after[0][1] else after[0][2]
        if ds is not None and ds > 0.40:
            faults.add('FAR')
        nxt = [(0.0 if ov else d) for a, ov, d in after if a <= s + 2.0]
        if ds is not None and len(nxt) >= 4 and min(nxt) >= ds - 0.005 and ds >= 0.2:
            faults.add('STICK')
    return faults

N = int(sys.argv[1]) if len(sys.argv) > 1 else 2000
SEED = int(sys.argv[2]) if len(sys.argv) > 2 else 1
CFGS = [('stock', Cfg()), ('fix-3', Cfg(cull='none')), ('exact culls', Cfg(cull='exact')),
        ('fix-3 + 6', Cfg(cull='none', furthest='fix6')), ('exact + 6', Cfg(cull='exact', furthest='fix6'))]
rnd = random.Random(SEED)
t0 = time.time()
stat = {n: {'IN': 0, 'FAR': 0, 'STICK': 0} for n, _ in CFGS}
fixed3 = fixedx = both = only3 = onlyx = 0
shown = 0
count = 0
OUT = 'rot_exp3_s%d.txt' % SEED
lines = []
while count < N:
    mh = (rnd.uniform(10, 40), rnd.uniform(10, 40), rnd.uniform(10, 40))
    model = make_box_model(vneg(mh), mh, rnd.sample(range(6), 6))
    half = (rnd.uniform(0.5, 4), rnd.uniform(0.5, 4), rnd.uniform(6, 16))
    # lean towards the model ( about y, top towards -x ), then a little about a random axis
    lean = rot_mat((0.0, 1.0, 0.0), -rnd.uniform(25, 80))
    R = mat_mul(lean, rot_mat(rand_unit(rnd), rnd.uniform(-20, 20)))
    cz = mh[2] - rnd.uniform(0.0, 2.0)
    cy = rnd.uniform(-0.5 * mh[1], 0.5 * mh[1])
    gap = rnd.uniform(0.2501, 1.5)
    lo, hi = mh[0] - 20.0, mh[0] + 60.0
    for it in range(60):
        mid = 0.5 * (lo + hi)
        ov, d = box_box(model.mn, model.mx, trm_verts_at(half, R, (mid, cy, cz), (0, 0, 0), (0, 0, 1), 0.0), half)
        if ov or d < gap:
            lo = mid
        else:
            hi = mid
    start = (hi, cy, cz)
    axis = rand_unit(rnd)
    angle = rnd.choice([-1, 1]) * rnd.uniform(3.0, 60.0)
    prof = profile(model, half, R, start, start, axis, angle, 0.25)
    count += 1
    res = {}
    for name, cfg in CFGS:
        tw = rotation180(model, half, R, start, start, axis, angle, cfg)
        fl = judge(prof, tw.fraction, angle)
        res[name] = (tw.fraction, fl, tw.contact[1] if tw.contact else '-')
        for k in fl:
            stat[name][k] += 1
    s_in = 'IN' in res['stock'][1]
    f_in = 'IN' in res['fix-3'][1]
    x_in = 'IN' in res['exact culls'][1]
    if s_in and not f_in:
        fixed3 += 1
    if s_in and not x_in:
        fixedx += 1
    if s_in and not f_in and not x_in:
        both += 1
    if not f_in and x_in:
        only3 += 1      # fix-3 keeps it out, the exact culls let it in: would disprove the exact culls
        lines.append('ONLY fix-3: case %d: stock %r fix-3 %r exact %r' % (count, res['stock'], res['fix-3'], res['exact culls']))
    if f_in and not x_in:
        onlyx += 1
    if s_in and not f_in and shown < 6:
        shown += 1
        first = [a for a, ov, d in prof if ov and d < -0.002]
        lines.append('case %d, angle %.4f, first overlap at %.3f: stock %.6f (%s) | fix-3 %.6f (%s) | exact %.6f (%s)' % (
            count, angle, first[0], res['stock'][0], res['stock'][2], res['fix-3'][0], res['fix-3'][2], res['exact culls'][0], res['exact culls'][2]))
        lines.append('   model half %r order %r' % (tuple(round(x, 6) for x in mh), model.order))
        lines.append('   trm half %r start %r' % (tuple(round(x, 6) for x in half), tuple(round(x, 6) for x in start)))
        lines.append('   trm axis %r' % (tuple(tuple(round(x, 9) for x in r) for r in R),))
        lines.append('   rotation about its own centre, axis %r' % (tuple(round(x, 9) for x in axis),))
    if count % 500 == 0 or count == N:
        with open(OUT, 'w', encoding='utf-8') as fh:
            print('family "lean", seed %d: %d cases, %.0f s' % (SEED, count, time.time() - t0), file=fh)
            for name, _ in CFGS:
                print('   %-12s IN %4d  FAR %4d  STICK %4d' % (name, stat[name]['IN'], stat[name]['FAR'], stat[name]['STICK']), file=fh)
            print('   stock IN and fix-3 not: %d; stock IN and exact culls not: %d; both: %d' % (fixed3, fixedx, both), file=fh)
            print('   fix-3 keeps out what the exact culls let in: %d; the other way round: %d' % (only3, onlyx), file=fh)
            for l in lines:
                print(l, file=fh)
print(open(OUT, encoding='utf-8').read())
