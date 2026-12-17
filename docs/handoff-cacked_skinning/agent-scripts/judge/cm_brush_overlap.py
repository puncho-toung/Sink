# cm_brush_overlap.py - judge: in a text .cm, how often does a point lie in two brushes of different contents?
# ( PointContents answers with the first brush it finds: CollisionModel_contents.cpp:512-515 ). Read only.
import re, sys, random
path = sys.argv[1]
n_points = int(sys.argv[2]) if len(sys.argv) > 2 else 200000
text = open(path, encoding='latin-1').read()
m0 = text.index('collisionModel')
m1 = text.find('collisionModel', m0 + 10)
world = text[m0:m1 if m1 > 0 else len(text)]
b0 = world.index('brushes')
sec = world[b0:]
num = r'(-?[0-9.]+(?:e[-+]?[0-9]+)?)'
brush_re = re.compile(r'(\d+)\s*\{(.*?)\}\s*\(\s*' + num + r'\s+' + num + r'\s+' + num + r'\s*\)\s*\(\s*' + num + r'\s+' + num + r'\s+' + num + r'\s*\)\s*"([^"]*)"', re.S)
plane_re = re.compile(r'\(\s*' + num + r'\s+' + num + r'\s+' + num + r'\s*\)\s*' + num)
brushes = []
for m in brush_re.finditer(sec[sec.index('{') + 1:]):
    planes = [tuple(float(x) for x in pm.groups()) for pm in plane_re.finditer(m.group(2))]
    if len(planes) != int(m.group(1)):
        continue
    mn = tuple(float(m.group(i)) for i in (3, 4, 5)); mx = tuple(float(m.group(i)) for i in (6, 7, 8))
    brushes.append((planes, mn, mx, m.group(9)))
print('%s: %d brushes in the world model' % (path, len(brushes)))
kinds = {}
for b in brushes:
    kinds[b[3]] = kinds.get(b[3], 0) + 1
for k in sorted(kinds, key=lambda k: -kinds[k]):
    print('   %6d  "%s"' % (kinds[k], k))
def inside(b, p):
    for i in range(3):
        if p[i] < b[1][i] or p[i] > b[2][i]:
            return False
    for (a, bb, c, d) in b[0]:
        if a * p[0] + bb * p[1] + c * p[2] - d >= 0.0:
            return False
    return True
# pairs of brushes of different contents whose bounds overlap, then points drawn inside the overlap of their bounds
rnd = random.Random(1)
order = sorted(range(len(brushes)), key=lambda i: brushes[i][1][0])
pairs = 0; real = 0; examples = []
for ii, i in enumerate(order):
    a = brushes[i]
    for j in order[ii + 1:]:
        b = brushes[j]
        if b[1][0] > a[2][0]:
            break
        if a[3] == b[3]:
            continue
        lo = [max(a[1][k], b[1][k]) for k in range(3)]; hi = [min(a[2][k], b[2][k]) for k in range(3)]
        if any(lo[k] >= hi[k] for k in range(3)):
            continue
        pairs += 1
        hit = None
        for t in range(200):
            p = tuple(rnd.uniform(lo[k], hi[k]) for k in range(3))
            if inside(a, p) and inside(b, p):
                hit = p
                break
        if hit:
            real += 1
            if len(examples) < 8:
                examples.append((a[3], b[3], hit))
print('pairs of brushes of different contents whose bounds overlap: %d; of them with a point inside both (200 draws each): %d' % (pairs, real))
for e in examples:
    print('   "%s" and "%s" at ( %.2f %.2f %.2f )' % (e[0], e[1], e[2][0], e[2][1], e[2][2]))
