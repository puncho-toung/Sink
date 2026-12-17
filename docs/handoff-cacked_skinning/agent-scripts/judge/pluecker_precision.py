# pluecker_precision.py - judge, phase 7, batch 2 (F5).
# How far from the origin does the sign of idPluecker::PermutedInnerProduct hold, in float as the engine computes it
# and in double from the same float inputs? Exact arithmetic ( fractions ) on the float inputs is the judge.
# The pairs are an edge of the model and a short moving edge that passes it at a known distance, as in a trace near an edge.
import struct, random, math, sys
from fractions import Fraction

def f32(x):
    return struct.unpack('f', struct.pack('f', x))[0]

class F:
    # float32 arithmetic: every operation rounded to float, as the engine's scalar code does
    @staticmethod
    def mul(a, b): return f32(a * b)
    @staticmethod
    def sub(a, b): return f32(a - b)
    @staticmethod
    def add(a, b): return f32(a + b)

def from_line_f(s, e):
    m, sb = F.mul, F.sub
    return (sb(m(s[0], e[1]), m(e[0], s[1])), sb(m(s[0], e[2]), m(e[0], s[2])), sb(s[0], e[0]),
            sb(m(s[1], e[2]), m(e[1], s[2])), sb(s[2], e[2]), sb(e[1], s[1]))
def pip_f(p, a):
    m, ad = F.mul, F.add
    r = m(p[0], a[4])
    for x, y in ((p[1], a[5]), (p[2], a[3]), (p[4], a[0]), (p[5], a[1]), (p[3], a[2])):
        r = ad(r, m(x, y))
    return r
def from_line_d(s, e):
    return (s[0] * e[1] - e[0] * s[1], s[0] * e[2] - e[0] * s[2], s[0] - e[0],
            s[1] * e[2] - e[1] * s[2], s[2] - e[2], e[1] - s[1])
def pip_d(p, a):
    return p[0] * a[4] + p[1] * a[5] + p[2] * a[3] + p[4] * a[0] + p[5] * a[1] + p[3] * a[2]
def from_line_x(s, e):
    s = [Fraction(x) for x in s]; e = [Fraction(x) for x in e]
    return from_line_d(s, e)

def unit(rnd):
    while True:
        v = [rnd.uniform(-1, 1) for i in range(3)]
        l = math.sqrt(sum(x * x for x in v))
        if 0.2 < l <= 1:
            return [x / l for x in v]

def cross(a, b): return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]

rnd = random.Random(11)
N = int(sys.argv[1]) if len(sys.argv) > 1 else 4000
print('wrong sign of the permuted inner product, of %d pairs each: an edge of the model ( length 8 to 64 ) and a moving' % N)
print('edge ( length 16 ) passing it at the given distance; both at the given offset from the origin of their coordinates')
print('%-28s %10s  %s' % ('offset', 'passing at', 'float wrong / double wrong'))
for off in ((0, 0, 0), (4096, -2048, 1024), (6000, -350, -120), (16384, 8192, -4096), (32768, -16384, 8192), (120000, -100000, 30000), (1000000, -800000, 200000)):
    for dist in (1.0, 0.25, 0.05, 0.01, 0.001):
        wf = wd = 0
        for i in range(N):
            c = [off[k] + rnd.uniform(-200, 200) for k in range(3)]
            d1 = unit(rnd); l1 = rnd.uniform(8, 64)
            d2 = unit(rnd)
            n = cross(d1, d2)
            ln = math.sqrt(sum(x * x for x in n))
            if ln < 0.3:
                continue
            n = [x / ln for x in n]
            sgn = rnd.choice([-1, 1])
            a1 = [f32(c[k] - d1[k] * l1 * rnd.uniform(0.2, 0.8)) for k in range(3)]
            b1 = [f32(a1[k] + d1[k] * l1) for k in range(3)]
            mid = [c[k] + n[k] * dist * sgn for k in range(3)]
            a2 = [f32(mid[k] - d2[k] * 8) for k in range(3)]
            b2 = [f32(mid[k] + d2[k] * 8) for k in range(3)]
            exact = pip_d(from_line_x(a1, b1), from_line_x(a2, b2))
            if exact == 0:
                continue
            f = pip_f(from_line_f(a1, b1), from_line_f(a2, b2))
            d = pip_d(from_line_d(a1, b1), from_line_d(a2, b2))
            if (f > 0) != (exact > 0):
                wf += 1
            if (d > 0) != (exact > 0):
                wd += 1
        print('%-28s %10g  %5d / %d' % ('(%g %g %g)' % off, dist, wf, wd))
