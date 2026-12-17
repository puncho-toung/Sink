# Extracts the GPU-skinning block (from "#if USE_GPU_SKINNING" to its "#endif") of every vertex shader under
# neo/shaders and groups the files by identical normalized text; prints how each group differs from the largest.
import os, re, sys, difflib
root = sys.argv[1]
blocks = {}
for dp, dn, fn in os.walk(root):
    for f in fn:
        if not f.endswith(".hlsl"): continue
        p = os.path.join(dp, f)
        t = open(p, errors="replace").read()
        if "matrices" not in t and "skinning.inc" not in t: continue
        inc = "skinning.inc" in t
        out = []
        for m in re.finditer(r"#if\s+USE_GPU_SKINNING(.*?)#endif", t, re.S):
            out.append(m.group(1))
        body = "\n----\n".join(out)
        norm = "\n".join(l.strip() for l in body.splitlines() if l.strip() and not l.strip().startswith("//"))
        blocks[os.path.relpath(p, root)] = (inc, norm)
groups = {}
for k, (inc, norm) in blocks.items():
    groups.setdefault(norm, []).append((k, inc))
ordered = sorted(groups.items(), key=lambda kv: -len(kv[1]))
base = ordered[0][0]
for i, (norm, files) in enumerate(ordered):
    print("GROUP %d: %d files, %d lines" % (i, len(files), len(norm.splitlines())))
    for f, inc in sorted(files): print("   ", f, "(includes skinning.inc)" if inc else "")
    if i > 0:
        for l in difflib.unified_diff(base.splitlines(), norm.splitlines(), lineterm="", n=0):
            print("      " + l)
