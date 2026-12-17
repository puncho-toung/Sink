"""mkbase.py WHO: makes testrig\\base-WHO, WHO's own game-data folder, if it is not there yet.
The engine writes into fs_basepath (a map's rebuilt .cm, generated\\collision\\*.bcmodel, every rbdmap output), so a shared
base would let one agent's run replace a file another agent's test reads. In base-WHO\\base the two folders the engine
writes into (maps, generated) are WHO's own copies; every other folder is a link to the shared testrig\\base\\base, and
the archive files in its root are hard links. Nothing here may be deleted recursively: the links lead into the game."""
import os, subprocess, sys

RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
OWN = ("maps", "generated")


def make(who):
    src = os.path.join(RIG, "base", "base")
    dst = os.path.join(RIG, "base-" + who, "base")
    done = os.path.join(RIG, "base-" + who, "READY.txt")
    if os.path.exists(done):
        return os.path.join(RIG, "base-" + who)
    os.makedirs(dst, exist_ok=True)
    for e in os.listdir(src):
        s, d = os.path.join(src, e), os.path.join(dst, e)
        if os.path.lexists(d):
            continue
        if os.path.isdir(s):
            if e.lower() in OWN:
                r = subprocess.run(["robocopy", s, d, "/E", "/XJ", "/NFL", "/NDL", "/NP", "/NJH", "/NJS", "/MT:16", "/R:1", "/W:1"],
                                   stdout=subprocess.DEVNULL)
                if r.returncode >= 8: sys.exit("copy of %s failed" % e)
            else:
                subprocess.run(["cmd", "/d", "/c", "mklink", "/J", d, os.path.realpath(s)], check=True, stdout=subprocess.DEVNULL)
        else:
            os.link(s, d)
    open(done, "w").write("made by mkbase.py; maps and generated are copies, the rest are links\n")
    return os.path.join(RIG, "base-" + who)


if __name__ == "__main__":
    for w in sys.argv[1:]:
        print(make(w))
