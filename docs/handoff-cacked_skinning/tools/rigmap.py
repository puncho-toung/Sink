"""rigmap.py WHO MAP [--exe RBDMAP] [--timeout S] [rbdmap options and +set ...]
Compiles maps/MAP.map with WHO's rbdmap into WHO's own game-data folder (testrig\\base-WHO) and save folder.
MAP has no "maps/" and no extension. The map file may lie in testrig\\save-WHO\\base\\maps or testrig\\base-WHO\\base\\maps.
Default exe: <WHO's tree>\\build-mx\\tools\\compilers\\Release\\rbdmap.exe (build it: build.py WHO --target rbdmap).
The output is kept as phase7\\logs\\rbdmap-WHO-MAP.log. Prints the exit code.
The outputs (.proc, .cm, ...) go where the engine puts them: testrig\\base-WHO\\base\\maps."""
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkbase

RIG = mkbase.RIG
P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TREES = {"cm": r"D:\NecroGame\claudespace\rbdoom-u7-cm", "sk": r"D:\NecroGame\claudespace\rbdoom-u7-sk",
         "dx": r"D:\NecroGame\claudespace\rbdoom-u7-dx", "main": r"D:\NecroGame\claudespace\rbdoom-unified"}
a = sys.argv[1:]
if len(a) < 2 or a[0] not in TREES:
    sys.exit(__doc__)
who, mapname = a[0], a[1]
rest = a[2:]
exe = os.path.join(TREES[who], "build-mx", "tools", "compilers", "Release", "rbdmap.exe")
timeout = 300
if "--exe" in rest: i = rest.index("--exe"); exe = os.path.abspath(rest[i + 1]); del rest[i:i + 2]
if "--timeout" in rest: i = rest.index("--timeout"); timeout = int(rest[i + 1]); del rest[i:i + 2]
if not os.path.exists(exe): sys.exit("no such exe: " + exe)
base = mkbase.make(who)
save = os.path.join(RIG, "save-" + who)
os.makedirs(os.path.join(save, "base"), exist_ok=True)
cmd = [exe, "-t", "+set", "fs_basepath", base.replace("\\", "/"), "+set", "fs_savepath", save.replace("\\", "/"),
       "+set", "fs_resourceLoadPriority", "0"] + rest + ["maps/" + mapname]
os.makedirs(os.path.join(P7, "logs"), exist_ok=True)
log = os.path.join(P7, "logs", "rbdmap-%s-%s.log" % (who, mapname.replace("/", "_")))
t = time.time()
with open(log, "w") as f:
    p = subprocess.Popen(cmd, cwd=r"D:\NecroGame\claudespace\NecroGameBuild", stdout=f, stderr=subprocess.STDOUT)
    try:
        code = p.wait(timeout)
    except subprocess.TimeoutExpired:
        p.kill(); p.wait(); code = "TIMEOUT after %d s, stopped" % timeout
print("rbdmap", who, mapname, "exit", code, "%.0f s" % (time.time() - t), "log:", log)
