"""enddeltas.py LOG SECTION: for the cases of SECTION whose fraction or end differ from 'base', how far the ends moved
(per kind: count, median, largest), and the result flips listed."""
import re, sys, math
KINDS = ["point", "box", "rotated box", "past 131072", "grazing", "long", "Rotation", "Motion", "Contacts", "Contents"]
PAT = re.compile(r"^tcase (\d+) (\d+): result (-?\d+) fraction (\S+) end \( (\S+) (\S+) (\S+) \)")
secs, cur = {}, None
for line in open(sys.argv[1], errors="replace"):
    if line.startswith("== cases "):
        cur = line.split()[2]; secs[cur] = {}; continue
    m = PAT.match(line) if cur else None
    if m:
        g = m.groups()
        secs[cur][int(g[0])] = (int(g[1]), g[2], float(g[3]), tuple(float(v) for v in g[4:7]))
b, s = secs["base"], secs[sys.argv[2]]
per = {}
flips = []
for i, (k, r, f, e) in b.items():
    k2, r2, f2, e2 = s[i]
    if r != r2:
        flips.append((i, KINDS[k], r, r2, f, f2, math.dist(e, e2)))
    elif f != f2 or e != e2:
        per.setdefault(KINDS[k], []).append(math.dist(e, e2))
for k, v in per.items():
    v.sort()
    print("%-12s %4d moved: median %.3g, 90%% %.3g, largest %.3g units" % (k, len(v), v[len(v) // 2], v[int(len(v) * 0.9)], v[-1]))
for i, k, r, r2, f, f2, d in flips:
    print("  case %d (%s): result %s -> %s, fraction %.6f -> %.6f, end moved %.3f" % (i, k, r, r2, f, f2, d))
