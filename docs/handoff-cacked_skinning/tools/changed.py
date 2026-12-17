"""changed.py WHO [--diff OUT]: the files of WHO's tree (neo only) that differ from the read-only reference copy rbdoom-u7-ref,
or exist in one of the two only. WHO = cm, sk, dx, main. With --diff OUT a unified diff of all of them is written to OUT
(reference first, so it reads as "what WHO changed")."""
import filecmp, os, subprocess, sys
TREES = {"cm": r"D:\NecroGame\claudespace\rbdoom-u7-cm", "sk": r"D:\NecroGame\claudespace\rbdoom-u7-sk",
         "dx": r"D:\NecroGame\claudespace\rbdoom-u7-dx", "main": r"D:\NecroGame\claudespace\rbdoom-unified"}
REF = r"D:\NecroGame\claudespace\rbdoom-u7-ref\neo"
who = sys.argv[1]
tree = os.path.join(TREES[who], "neo")
SKIP_DIRS = {".git"}
def files(root):
    out = set()
    for d, dn, fn in os.walk(root):
        dn[:] = [x for x in dn if x not in SKIP_DIRS]
        for f in fn:
            out.add(os.path.relpath(os.path.join(d, f), root))
    return out
a, b = files(REF), files(tree)
changed = sorted(f for f in a & b if not filecmp.cmp(os.path.join(REF, f), os.path.join(tree, f), shallow=False))
added = sorted(b - a); removed = sorted(a - b)
for f in changed: print("changed", f)
for f in added: print("added  ", f)
for f in removed: print("removed", f)
print("%s: %d changed, %d added, %d removed" % (who, len(changed), len(added), len(removed)))
if "--diff" in sys.argv:
    out = sys.argv[sys.argv.index("--diff") + 1]
    with open(out, "wb") as o:
        for f in changed + added:
            x = os.path.join(REF, f) if f in a else "NUL"
            r = subprocess.run(["git", "-c", "core.autocrlf=false", "diff", "--no-index", "--no-color", "--", x, os.path.join(tree, f)], capture_output=True)
            o.write(r.stdout)
    print("diff written to", out)
