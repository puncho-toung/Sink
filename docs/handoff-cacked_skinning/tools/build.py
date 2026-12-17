"""build.py WHO [--config Release|Debug|RelWithDebInfo] [--target NAME]
Builds WHO's own tree: cm, sk, dx = D:\\NecroGame\\claudespace\\rbdoom-u7-WHO, main = rbdoom-unified (the director's).
Prints the error lines and the tail; the whole output is phase7/logs/build-WHO-NN.log.
After a good build of the game it copies the exe to phase7/bin/WHO-NN.exe (WHO-NN-dbg.exe for Debug) and prints
that path. Test the copy, so that a later build cannot replace what a result came from.
Targets: RBDoom3BFG (default: everything), rbdmap, rbgltfconv, idlib, Shaders."""
import os, re, shutil, subprocess, sys, time

P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TREES = {"cm": r"D:\NecroGame\claudespace\rbdoom-u7-cm", "sk": r"D:\NecroGame\claudespace\rbdoom-u7-sk",
         "dx": r"D:\NecroGame\claudespace\rbdoom-u7-dx", "main": r"D:\NecroGame\claudespace\rbdoom-unified"}
CMAKE = r"C:\Program Files\CMake\bin\cmake.exe"

a = sys.argv[1:]
if not a or a[0] not in TREES:
    sys.exit(__doc__)
who, cfg, target = a[0], "Release", None
if "--config" in a: cfg = a[a.index("--config") + 1]
if "--target" in a: target = a[a.index("--target") + 1]
bdir = os.path.join(TREES[who], "build-mx")
for d in ("logs", "bin"):
    os.makedirs(os.path.join(P7, d), exist_ok=True)
n = 1
while os.path.exists(os.path.join(P7, "logs", "build-%s-%02d.log" % (who, n))): n += 1
log = os.path.join(P7, "logs", "build-%s-%02d.log" % (who, n))
cmd = [CMAKE, "--build", bdir, "--config", cfg, "--parallel"]
if target: cmd += ["--target", target]
t = time.time()
with open(log, "w") as f:
    code = subprocess.call(cmd, stdout=f, stderr=subprocess.STDOUT)
lines = open(log, errors="replace").read().splitlines()
seen = set()
for l in lines:
    if re.search(r"(: (fatal )?error |: error LNK|error MSB)", l):
        key = l.strip()
        if key not in seen:
            seen.add(key)
            if len(seen) <= 40: print(key[:400])
if len(seen) > 40: print("... %d error lines in all" % len(seen))
for l in lines[-4:]: print(l[:300])
if code == 0 and target in (None, "RBDoom3BFG"):
    exe = os.path.join(bdir, cfg, "RBDoom3BFG.exe")
    if os.path.exists(exe):
        tag = {"Release": "", "Debug": "-dbg"}.get(cfg, "-" + cfg.lower())
        dst = os.path.join(P7, "bin", "%s-%02d%s.exe" % (who, n, tag))
        shutil.copy2(exe, dst)
        mp = exe[:-4] + ".map"
        if os.path.exists(mp): shutil.copy2(mp, dst[:-4] + ".map")
        print("exe:", dst)
print("build", who, cfg, "exit", code, "%.0f s" % (time.time() - t), "log:", log)
sys.exit(code)
