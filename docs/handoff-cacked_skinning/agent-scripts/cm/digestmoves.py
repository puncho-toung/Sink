"""digestmoves.py LOG: for each '== cases NAME' section of a clipTraceTest dump (g_selftestTraceCases 1) against the
section 'base': per test kind, cases whose result, fraction or end changed (fraction down / up / result flips), and hits
whose contact alone changed, by field."""
import re, sys
from collections import Counter, defaultdict
sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
KINDS = ["point", "box", "rotated box", "past 131072", "grazing", "long", "Rotation", "Motion", "Contacts", "Contents"]
PAT = re.compile(r"^tcase (\d+) (\d+): result (-?\d+) fraction (\S+) end \( (\S+) (\S+) (\S+) \) type (-?\d+) normal \( (\S+) (\S+) (\S+) \) dist (\S+) "
                 r"point \( (\S+) (\S+) (\S+) \) feature (-?\d+)/(-?\d+) entity (-?\d+) id (-?\d+) '([^']*)' probe (\d)")
secs, cur = {}, None
for line in open(sys.argv[1], errors="replace"):
    if line.startswith("== cases "):
        cur = line.split()[2]; secs[cur] = {}; continue
    m = PAT.match(line) if cur else None
    if m:
        g = m.groups()
        secs[cur][int(g[0])] = dict(test=int(g[1]), result=g[2], fraction=float(g[3]), end=g[4:7], type=g[7], normal=g[8:11], dist=g[11],
                                     point=g[12:15], feature=g[15], trm=g[16], entity=g[17], id=g[18])
base = secs["base"]
for name, s in secs.items():
    if name == "base":
        continue
    per = defaultdict(Counter)
    for i, b in base.items():
        x = s.get(i)
        if x is None:
            continue
        k = KINDS[b["test"]]
        if x["result"] != b["result"]:
            per[k]["result " + b["result"] + "->" + x["result"]] += 1
        elif x["fraction"] != b["fraction"] or x["end"] != b["end"]:
            per[k]["fraction down" if x["fraction"] < b["fraction"] else ("fraction up" if x["fraction"] > b["fraction"] else "end only")] += 1
        elif b["result"] != "0" and any(x[f] != b[f] for f in ("type", "normal", "dist", "point", "feature", "trm", "entity", "id")):
            for f in ("type", "normal", "dist", "point", "feature", "trm"):
                if x[f] != b[f]:
                    per[k]["contact " + f] += 1
            per[k]["contact only"] += 1
    total = sum(v for c in per.values() for kk, v in c.items() if not kk.startswith("contact ") or kk == "contact only")
    print("== %s: %d cases changed" % (name, total))
    for k in KINDS:
        if per[k]:
            print("   %-12s %s" % (k, ", ".join("%s %d" % kv for kv in sorted(per[k].items()))))
