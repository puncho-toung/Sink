"""rigrun.py WHO LABEL MAP CFG --exe PATH [--timeout S] [+set name value ...] [+other commands]
One run of the game on the test rig, in WHO's own save folder (WHO = cm, sk, dx, main):
  D:\\NecroGame\\claudespace\\plans\\skinning-anim-collision-2026-12-14\\testrig\\save-WHO\\base
which holds WHO's cfgs, caches (generated\\), console log, screenshots and a link to the compiled shaders of
WHO's own tree. The game data is WHO's own testrig\\base-WHO (see mkbase.py): its maps and generated folders are
WHO's copies, because the engine writes there (a rebuilt map .cm, generated\\collision\\*.bcmodel); the rest are
links to the shared data. Runs of different agents therefore cannot change each other's files.
MAP: a map name, or - for none. CFG: a file in save-WHO\\base that must end in quit.
The console log is copied to phase7\\logs\\run-WHO-LABEL.log. One game runs at a time, for all agents together; the next waits.
Two runs of the same WHO never overlap (they share a save folder and its console log): the second waits.
The run is a muted 1280x720 window on DX12 with v-sync off; later +set arguments override that
(+set r_graphicsAPI vulkan). Stops only the process it started."""
import os, shutil, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkbase

RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TREES = {"cm": r"D:\NecroGame\claudespace\rbdoom-u7-cm", "sk": r"D:\NecroGame\claudespace\rbdoom-u7-sk",
         "dx": r"D:\NecroGame\claudespace\rbdoom-u7-dx", "main": r"D:\NecroGame\claudespace\rbdoom-unified"}


def setup(who):
    save = os.path.join(RIG, "save-" + who)
    base = os.path.join(save, "base")
    if not os.path.isdir(base):
        os.makedirs(os.path.join(base, "savegame"))
        src = os.path.join(RIG, "save", "base")
        for f in os.listdir(src):
            if f.lower().endswith(".cfg"): shutil.copy2(os.path.join(src, f), base)
        pb = os.path.join(src, "savegame", "profile.bin")
        if os.path.exists(pb): shutil.copy2(pb, os.path.join(base, "savegame"))
    rp = os.path.join(base, "renderprogs2")
    if not os.path.exists(rp):
        subprocess.run(["cmd", "/d", "/c", "mklink", "/J", rp, os.path.join(TREES[who], "base", "renderprogs2")],
                       check=True, stdout=subprocess.DEVNULL)
    return save


def alive(pid):
    out = subprocess.run(["tasklist", "/FI", "PID eq %d" % pid, "/NH", "/FO", "CSV"], capture_output=True, text=True).stdout
    return ('"%d"' % pid) in out


# One game at a time for all agents together (the owner, 17 December 14:10: the games came up over each other on his
# screen; and a game that loses the focus to another game's window pauses, so two at once also spoil each other's runs).
def take_slot(names=("slot1",), why="another agent's game is running; waiting for it to end"):
    told = False
    while True:
        for n in names:
            d = os.path.join(P7, "GAME-" + n)
            try:
                os.mkdir(d)
            except FileExistsError:
                try:
                    pid = int(open(os.path.join(d, "pid")).read())
                    if not alive(pid): shutil.rmtree(d, ignore_errors=True)   # its runner is gone
                except (OSError, ValueError):
                    # no pid yet: being set up, unless its runner was stopped between the two steps (seen after the
                    # session ended at 12:32 on 17 December: a slot without a pid blocked every later run)
                    try:
                        if time.time() - os.path.getmtime(d) > 60: shutil.rmtree(d, ignore_errors=True)
                    except OSError:
                        pass
                continue
            open(os.path.join(d, "pid"), "w").write(str(os.getpid()))
            return d
        if not told: print(why, flush=True); told = True
        time.sleep(3)


a = sys.argv[1:]
if len(a) < 4 or a[0] not in TREES or "--exe" not in a:
    sys.exit(__doc__)
who, label, mapname, cfg = a[0], a[1], a[2], a[3]
rest = a[4:]
i = rest.index("--exe"); exe = os.path.abspath(rest[i + 1]); del rest[i:i + 2]
timeout = 300
if "--timeout" in rest: i = rest.index("--timeout"); timeout = int(rest[i + 1]); del rest[i:i + 2]
if not os.path.exists(exe): sys.exit("no such exe: " + exe)
save = setup(who)
if not os.path.exists(os.path.join(save, "base", cfg)): sys.exit("no such cfg in save-%s\\base: %s" % (who, cfg))
sets = {"win_allowMultipleInstances": "1", "fs_basepath": mkbase.make(who).replace("\\", "/"),
        "fs_savepath": save.replace("\\", "/"), "fs_resourceLoadPriority": "0", "com_allowConsole": "1",
        "developer": "1", "com_disableAutoSaves": "1", "logFile": "2", "s_volume_dB": "-100", "r_fullscreen": "0",
        "r_windowWidth": "1280", "r_windowHeight": "720", "r_swapInterval": "0",
        "r_graphicsAPI": "dx12", "com_simdMode": "1"}
cmd = [exe]
for k, v in sets.items(): cmd += ["+set", k, v]
cmd += rest
cmd += ["+devmap", mapname, "+wait", "120", "+exec", cfg] if mapname != "-" else ["+wait", "60", "+exec", cfg]
kept = {}
for f in (os.path.join(save, "base", "D3BFGConfig.cfg"), os.path.join(save, "base", "savegame", "profile.bin")):
    if os.path.exists(f): kept[f] = open(f, "rb").read()          # a run leaves no setting behind
log = os.path.join(save, "base", "qconsole.log")
own = take_slot(("who-" + who,), "another run of %s is using its save folder; waiting for it" % who)   # one game a save folder
slot = take_slot()
try:
    if os.path.exists(log): os.remove(log)
    t = time.time()
    p = subprocess.Popen(cmd, cwd=r"D:\NecroGame\claudespace\NecroGameBuild")
    try:
        code = p.wait(timeout)
    except subprocess.TimeoutExpired:
        p.kill(); p.wait(); code = "TIMEOUT after %d s, stopped" % timeout
    dt = time.time() - t
finally:
    shutil.rmtree(slot, ignore_errors=True)
    shutil.rmtree(own, ignore_errors=True)
if "--keepcfg" not in sys.argv:
    for f, d in kept.items(): open(f, "wb").write(d)
os.makedirs(os.path.join(P7, "logs"), exist_ok=True)
out = os.path.join(P7, "logs", "run-%s-%s.log" % (who, label))
if os.path.exists(log):
    shutil.copy(log, out)
    print(who, label, "exit", code, "%.0f s" % dt, "log:", out)
else:
    print(who, label, "exit", code, "%.0f s" % dt, "NO console log was written")
