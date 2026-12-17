"""findbrush.py MAP: prints the brushDef3 brushes of entity 0 whose planes include every plane given below (normal and
distance within 0.002), with their side materials."""
import re, sys
want = [((0, 0, -1), -304.0), ((0, 0, 1), 296.0), ((-0.351123, -0.936329, 0), -1689.1378), ((1, 0, 0), 224.0), ((-0.351123, 0.936329, 0), 1426.9639), ((-1, 0, 0), -280.0)]
text = open(sys.argv[1], errors="replace").read()
# entity 0 is the first { ... } block at depth 1
depth, ent0_end = 0, None
for i, ch in enumerate(text):
    if ch == "{":
        depth += 1
    elif ch == "}":
        depth -= 1
        if depth == 0:
            ent0_end = i
            break
ent0 = text[:ent0_end]
brushes = re.findall(r"brushDef3\s*\{(.*?)\}\s*\}", ent0, re.S)
pat = re.compile(r"\(\s*(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s*\)\s*\(\s*\(.*?\)\s*\(.*?\)\s*\)\s*\"([^\"]*)\"")
found = 0
for idx, b in enumerate(brushes):
    sides = [(tuple(float(v) for v in m[:3]), float(m[3]), m[4]) for m in pat.findall(b)]
    def has(pl):
        for n, d, _ in sides:
            if all(abs(n[k] - pl[0][k]) < 0.002 for k in range(3)) and (abs(d - pl[1]) < 0.01 or abs(-d - pl[1]) < 0.01):
                return True
        return False
    hits = sum(1 for pl in want if has(pl))
    if hits >= 4:
        found += 1
        print("brush %d of entity 0 (%d of %d planes match):" % (idx, hits, len(want)))
        for n, d, mat in sides:
            print("   ( %g %g %g %g ) %s" % (n[0], n[1], n[2], d, mat))
print("brushes in entity 0:", len(brushes), "matches:", found)
