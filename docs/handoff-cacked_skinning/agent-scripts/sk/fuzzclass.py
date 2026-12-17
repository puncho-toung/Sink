"""fuzzclass.py WHO [RESULTS]: what was changed in every case of the damaged-cache corpus that loaded and differs from its good
file ( cachefuzz.py's "loaded, DIFFERS" ): the changed bytes mapped to the fields of the format walk ( cachefuzz.py ), each
field named by what the readers could know of it. A case that changed only values no rule covers ( a float, a name's
letters, a flag that stays 0 or 1, an index that stays in range ) cannot be told from the good file by a reader; one that
changed a count or a length is listed by name: that would be a reader that misses a rule."""
import importlib.util, os, re, sys
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
P7 = os.path.dirname(os.path.dirname(HERE))
WHO = sys.argv[1] if len(sys.argv) > 1 else "sk"
RESULTS = sys.argv[2] if len(sys.argv) > 2 else os.path.join(P7, "sk", "cachefuzz-%s.txt" % WHO)

# cachefuzz.py's walks and file finder, without running its steps
sys.argv = [os.path.join(HERE, "cachefuzz.py"), WHO, "none", "--nothing"]
spec = importlib.util.spec_from_file_location("cachefuzz", os.path.join(HERE, "cachefuzz.py"))
cf = importlib.util.module_from_spec(spec)
src = open(os.path.join(HERE, "cachefuzz.py"), encoding="utf-8").read()
src = src[:src.index('if "--prime" in steps:')]
exec(compile(src, "cachefuzz.py", "exec"), cf.__dict__)

VERT = [(0, 12, "vertex position"), (12, 16, "vertex st"), (16, 20, "vertex normal"), (20, 24, "vertex tangent"),
        (24, 28, "vertex joint index"), (28, 32, "vertex weight")]


def kind_of(name, kind, inner):
    """what a reader can know of a field: its rule"""
    n = name.split(".")[-1]
    if n in ("verts",):
        for a, b, what in VERT:
            if a <= inner % 32 < b:
                return what
    if n in ("bounds", "defaultPose", "invertedDefaultPose", "baseFrame", "componentFrames", "totalDelta", "maxJointVertDist",
             "mocVerts", "shadowVerts", "dominantTris"):
        return "float values ( %s )" % n
    if kind == "bytes":
        return "a name's letters ( %s )" % n
    if kind == "bool":
        return "a flag ( %s )" % n
    if kind in ("i64",):
        return "a time stamp"
    if n in ("indexes", "silIndexes", "mirroredVerts", "dupVerts", "mocIndexes", "meshJoints", "silEdges"):
        return "an index list ( %s )" % n
    if kind == "index" or n in ("parent", "parentNum", "firstComponent", "surfaceNum"):
        return "an index ( %s )" % n
    if kind == "magic":
        return "a magic"
    if kind in ("count", "strlen"):
        return "A COUNT OR LENGTH ( %s )" % name
    return "a value without a rule ( %s )" % n


goods = {}
for tag, kind, pattern, source, extra in cf.GOOD:
    b, rel = cf.find_good(pattern)
    if b is None:
        continue
    goods[tag] = (kind, rel, b)

rows = [l.rstrip("\n").split("\t") for l in open(RESULTS, encoding="latin1") if l.strip()]
byset = defaultdict(Counter)
counts = []
examples = {}
for key, verdict, extra in (r + [""] * (3 - len(r)) for r in rows):
    if not verdict.startswith("loaded, DIFFERS"):
        continue
    cid = key.rsplit("_", 1)[0]
    vtag = cid.split("_")[0]
    base = vtag[:-1] if vtag[-1] in "bt" and vtag[:-1] in goods else vtag
    kind, rel, good = goods[base]
    if vtag != base:
        good = good[:-12]
    bad = open(os.path.join(cf.CORPUS, cid + ".bin"), "rb").read()
    if vtag.endswith("t") and vtag != base:
        bad = bad[:-12]
    fields = cf.walk(kind, rel, good)
    changed = set()
    for off, size, k, name in fields:
        a, b = good[off:off + size], bad[off:off + size]
        if a != b:
            for i in range(size):
                if i >= len(b) or a[i] != b[i]:
                    changed.add(kind_of(name, k, i))
                    break
    if len(bad) != len(good):
        changed.add("A LENGTH CHANGE")
    what = " + ".join(sorted(changed)) or "nothing ( equal bytes )"
    byset[vtag][what] += 1
    if any(w.isupper() for w in what.split()):
        counts.append((key, what))
    examples.setdefault((vtag, what), key)

for vtag in sorted(byset):
    print("%s: %d cases loaded and differ" % (vtag, sum(byset[vtag].values())))
    for what, n in byset[vtag].most_common():
        print("   %5d  %s   e.g. %s" % (n, what, examples[(vtag, what)]))
print("cases where a count, a length or the file's length changed and the file still loaded: %d" % len(counts))
for key, what in counts[:40]:
    print("   ", key, what)
