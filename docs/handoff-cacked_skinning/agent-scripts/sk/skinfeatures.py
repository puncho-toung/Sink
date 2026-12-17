# For each skinned vertex shader: which attributes the GPU-skinning block transforms, and every later line that still reads
# an unskinned vertex attribute (vertex.position / vertex.normal / vertex.tangent) after the block.
import os, re, sys
root = sys.argv[1]
inc_text = open(os.path.join(root, "skinning.inc.hlsl"), errors="replace").read()
for dp, dn, fn in os.walk(root):
    for f in sorted(fn):
        if not f.endswith(".vs.hlsl"): continue
        p = os.path.join(dp, f)
        t = open(p, errors="replace").read()
        if "matrices" not in t: continue
        inc = '#include "skinning.inc.hlsl"' in t or "skinning.inc.hlsl" in t
        full = t.replace('#include "skinning.inc.hlsl"', inc_text) if inc else t
        m = re.search(r"#if\s+USE_GPU_SKINNING(?!.*?StructuredBuffer)(.*?)#endif", full, re.S)
        blocks = [b for b in re.finditer(r"#if\s+USE_GPU_SKINNING(.*?)#endif", full, re.S) if "matX" in b.group(1)]
        if not blocks:
            print("%-50s NO SKIN BLOCK" % os.path.relpath(p, root)); continue
        b = blocks[0]
        body = b.group(1)
        feats = []
        feats.append("guard" if "rpEnableSkinning" in body else "NOGUARD")
        feats.append("pos" if re.search(r"dot4\(\s*matX\s*,\s*vertex\.position", body) else "-pos")
        feats.append("nrm" if re.search(r"dot3\(\s*matX\s*,\s*vNormal|dot3\(\s*matX\s*,\s*normal", body) else "-nrm")
        feats.append("tan" if re.search(r"dot3\(\s*matX\s*,\s*vTangent|dot3\(\s*matX\s*,\s*tangent", body) else "-tan")
        feats.append("255.1x%d" % len(re.findall(r"255\.1\s*\*\s*3\.0", body)))
        nidx = len(re.findall(r"matrices\[", body))
        feats.append("idx%d" % nidx)
        after = full[b.end():]
        late = []
        for ln in after.splitlines():
            s = ln.strip()
            if s.startswith("//"): continue
            if re.search(r"vertex\.(position|normal|tangent)\b", s):
                late.append(s)
        print("%-50s %s" % (os.path.relpath(p, root), " ".join(feats)))
        for s in late: print("        after-block reads: " + s[:150])
