# rot_exp1.py - judge, phase 7, batch 2: single cases through rotport.py
#  0. the port's own conventions checked (idRotation against CM_RotatePoint; a plain collision each way)
#  1. the case that fix-3 as written stops at fraction 0 although nothing is within reach (E1)
#  2. the case fix-3 was written for (a vertex behind a plane that rises over the polygon and comes down on it) (E2)
import math, random, sys
from rotport import *

ID = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))

def show(tag, tw, model, half, R, start, rorg, axis, angle):
    f = tw.fraction
    tv = trm_verts_at(half, R, start, tw.origin, axis, angle * f)
    ov, dist = box_box(model.mn, model.mx, tv, half)
    print('  %-34s fraction %.6f  %s  | at the stop: %s %.4f' % (tag, f, tw.contact[1] if tw.contact else '-', 'OVERLAP' if ov else 'apart by', dist))

def clearance(model, half, R, start, rorg, axis, angle, steps=400):
    d = vdot(axis, rorg) - vdot(axis, start)
    origin = vsub(rorg, vmul(axis, d))
    lo = INF
    first = None
    for i in range(steps + 1):
        a = angle * i / steps
        ov, dist = box_box(model.mn, model.mx, trm_verts_at(half, R, start, origin, axis, a), half)
        if ov:
            if first is None:
                first = a
            dist = 0.0
        lo = min(lo, dist)
    return lo, first

CFGS = [
    ('stock', Cfg()),
    ('fix-3 alone', Cfg(cull='none')),
    ('fix-2,3,5,6 (cm)', Cfg(root='fix2', cull='none', furthest='fix6', edge2='fix5')),
    ('exact culls + fix-2,5a,6', Cfg(root='fix2', cull='exact', furthest='fix6', edge2='fix5a')),
]

# ---- 0. conventions
random.seed(5)
worst = 0.0
for i in range(2000):
    ax = vnorm((random.uniform(-1, 1), random.uniform(-1, 1), random.uniform(-1, 1)))
    o = (random.uniform(-9, 9), random.uniform(-9, 9), random.uniform(-9, 9))
    p = (random.uniform(-9, 9), random.uniform(-9, 9), random.uniform(-9, 9))
    ang = random.uniform(-179, 179)
    a = rot_point(p, o, rot_mat(ax, ang))
    b = cm_rotate_point(p, o, ax, math.tan(math.radians(ang) * 0.5))
    worst = max(worst, vlen(vsub(a, b)))
print('0. idRotation::RotatePoint against CM_RotatePoint( tan( angle / 2 ) ), 2000 random: largest difference %.3g' % worst)

model = make_box_model((-50.0, -50.0, -50.0), (50.0, 50.0, 50.0))
# a plain collision of a trm vertex on the model's top face: a small cube above the face, tilted, turned about a far axis
half = (2.0, 2.0, 2.0)
R = rot_mat(vnorm((1.0, 1.0, 0.0)), 35.0)
start = (0.0, 0.0, 56.0)
rorg = (30.0, 0.0, 56.0)
axis = (0.0, 1.0, 0.0)
for ang in (20.0, -20.0):
    lo, first = clearance(model, half, R, start, rorg, axis, ang)
    print('0. plain case, angle %+.0f: least distance over the whole turn %.4f, first overlap at %s' % (ang, lo, first))
    for name, cfg in CFGS:
        show(name, rotation180(model, half, R, start, rorg, axis, ang, cfg), model, half, R, start, rorg, axis, ang)
# a plain collision of a model vertex on a trm face: a large flat box turning down onto the model's top corner
half = (20.0, 20.0, 1.0)
R = ID
start = (60.0, 60.0, 56.0)
rorg = (60.0, 60.0, 56.0)
axis = vnorm((1.0, -1.0, 0.0))
for ang in (25.0, -25.0):
    lo, first = clearance(model, half, R, start, rorg, axis, ang)
    print('0. model vertex case, angle %+.0f: least distance %.4f, first overlap at %s' % (ang, lo, first))
    for name, cfg in CFGS:
        show(name, rotation180(model, half, R, start, rorg, axis, ang, cfg), model, half, R, start, rorg, axis, ang)

# ---- 1. E1: a tall box beside a ledge, its bottom 0.3 below the ledge's top, 0.5 clear of its side, turning about
# its own centre so that its bottom swings away from the ledge
print()
print('1. E1: box half (3 2 10) at (53.5 0 59.7) beside the model box (-50..50)^3, about its own centre, axis y')
half = (3.0, 2.0, 10.0)
R = ID
start = (53.5, 0.0, 59.7)
rorg = start
axis = (0.0, 1.0, 0.0)
for ang in (5.0, -5.0):
    lo, first = clearance(model, half, R, start, rorg, axis, ang)
    tv = trm_verts_at(half, R, start, start, axis, ang * 0.001)
    print('   angle %+.1f: distance at the start %.4f, least over the whole turn %.4f, first overlap %s; vertex 0 goes from %s to %s' % (
        ang, box_box(model.mn, model.mx, trm_verts_at(half, R, start, start, axis, 0.0), half)[1], lo, first,
        '(%.3f %.3f %.3f)' % trm_verts_at(half, R, start, start, axis, 0.0)[0], '(%.3f %.3f %.3f)' % trm_verts_at(half, R, start, start, axis, ang)[0]))
    for name, cfg in CFGS:
        for order in (None, [5, 4, 3, 2, 1, 0]):
            m = make_box_model((-50.0, -50.0, -50.0), (50.0, 50.0, 50.0), order)
            show(name + (' rev' if order else ''), rotation180(m, half, R, start, rorg, axis, ang, cfg), m, half, R, start, rorg, axis, ang)

# ---- 2. E2: what fix-3 is for: the centre just below the top plane, most of the box above it, turning into the slab
print()
print('2. E2: box half (2 2 9) tilted, centre 0.06 below the top plane and beside the model box, turning onto its top')
half = (2.0, 2.0, 9.0)
R = rot_mat((0.0, 1.0, 0.0), 0.0)
start = (52.6, 0.0, 49.94)
rorg = start
axis = (0.0, 1.0, 0.0)
for ang in (40.0, -40.0):
    lo, first = clearance(model, half, R, start, rorg, axis, ang)
    print('   angle %+.1f: distance at the start %.4f, least over the whole turn %.4f, first overlap %s' % (
        ang, box_box(model.mn, model.mx, trm_verts_at(half, R, start, start, axis, 0.0), half)[1], lo, first))
    for name, cfg in CFGS:
        show(name, rotation180(model, half, R, start, rorg, axis, ang, cfg), model, half, R, start, rorg, axis, ang)
