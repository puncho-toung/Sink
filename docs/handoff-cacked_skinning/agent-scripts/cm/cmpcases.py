"""cmpcases.py LOG_A SECTION_A LOG_B SECTION_B
Compares the per-case lines (tcase, g_selftestTraceCases 1) of two clipTraceTest runs: the section of a log is the
block after the line '== cases NAME'. Prints, per test kind, how many cases differ and in which fields, and the cases
that differ in fraction or end (not only in the contact), and the cases counted on a probe by the test's guess."""
import re, sys
from collections import Counter, defaultdict

KINDS = ["point", "box", "rotated box", "past 131072", "grazing", "long", "Rotation", "Motion", "Contacts", "Contents"]
PAT = re.compile(r"^tcase (\d+) (\d+): result (-?\d+) fraction (\S+) end \( (\S+) (\S+) (\S+) \) type (-?\d+) normal \( (\S+) (\S+) (\S+) \) dist (\S+) "
                 r"point \( (\S+) (\S+) (\S+) \) feature (-?\d+)/(-?\d+) entity (-?\d+) id (-?\d+) '([^']*)' probe (\d)( by the test's guess)?")


def section(path, name):
    out, on = {}, False
    for line in open(path, errors="replace"):
        line = line.rstrip("\n")
        if line.startswith("== cases "):
            on = line.strip() == "== cases " + name
            continue
        if on:
            m = PAT.match(line)
            if m:
                g = m.groups()
                out[int(g[0])] = {"test": int(g[1]), "result": g[2], "fraction": g[3], "end": g[4:7], "type": g[7], "normal": g[8:11],
                                  "dist": g[11], "point": g[12:15], "feature": g[15], "trmFeature": g[16], "entity": g[17], "id": g[18],
                                  "material": g[19], "probe": g[20], "guess": g[21] is not None}
    return out


a = section(sys.argv[1], sys.argv[2])
b = section(sys.argv[3], sys.argv[4])
print("cases: %d and %d" % (len(a), len(b)))
fields = ["result", "fraction", "end", "type", "normal", "dist", "point", "feature", "trmFeature", "entity", "id", "material", "probe"]
per = defaultdict(Counter)
moved = []
for i in sorted(set(a) & set(b)):
    x, y = a[i], b[i]
    # a miss leaves the contact of an earlier trace in it (clipTraceTest digests the contact only on a hit)
    hit = x["result"] != "0" or y["result"] != "0"
    diff = [f for f in fields if x[f] != y[f] and (hit or f in ("result", "fraction", "end"))]
    if diff:
        per[KINDS[x["test"]]]["cases"] += 1
        for f in diff:
            per[KINDS[x["test"]]][f] += 1
        if "fraction" in diff or "end" in diff or "result" in diff:
            moved.append((i, x, y))
for k in KINDS:
    if per[k]:
        print("%-12s %s" % (k, ", ".join("%s %d" % kv for kv in per[k].items())))
print("cases whose result, fraction or end differ: %d" % len(moved))
ties = [(i, a[i], b[i]) for i in sorted(set(a) & set(b)) if a[i]["result"] != "0" and (a[i]["fraction"], a[i]["end"]) == (b[i]["fraction"], b[i]["end"])
        and (a[i]["normal"], a[i]["point"], a[i]["type"], a[i]["trmFeature"]) != (b[i]["normal"], b[i]["point"], b[i]["type"], b[i]["trmFeature"])]
print("hits at the same fraction and end with another contact (type, normal, point or trace model feature): %d" % len(ties))
for i, x, y in ties[:8]:
    print("  case %d (%s) fraction %s: type %s feature %s/%s normal %s point %s  |  type %s feature %s/%s normal %s point %s" % (
        i, KINDS[x["test"]], x["fraction"], x["type"], x["feature"], x["trmFeature"], x["normal"], x["point"],
        y["type"], y["feature"], y["trmFeature"], y["normal"], y["point"]))
for i, x, y in moved[:12]:
    print("  case %d (%s): fraction %s end %s type %s feature %s/%s normal %s  |  fraction %s end %s type %s feature %s/%s normal %s" % (
        i, KINDS[x["test"]], x["fraction"], x["end"], x["type"], x["feature"], x["trmFeature"], x["normal"],
        y["fraction"], y["end"], y["type"], y["feature"], y["trmFeature"], y["normal"]))
for name, s in ((sys.argv[2], a), (sys.argv[4], b)):
    c = Counter(KINDS[v["test"]] for v in s.values() if v["guess"])
    p = Counter(KINDS[v["test"]] for v in s.values() if v["probe"] == "1" and not v["guess"])
    print("%s: counted on a probe by the test's guess (a world contact on polygon id 0, trm vertex 0): %s; on a probe by id: %s" % (
        name, dict(c), dict(p)))
