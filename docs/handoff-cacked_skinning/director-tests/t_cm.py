"""t_cm.py: the director's checks of the collision fixes of phase 7, each against the frozen exe (before) and the fixed one.
Usage: t_cm.py NEW_EXE. Prints one line a check. Everything is written into testrig\\save-main and testrig\\base-main."""
import filecmp, os, re, shutil, subprocess, sys
PY = sys.executable
P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
SAVE = os.path.join(RIG, "save-main", "base"); BASE = os.path.join(RIG, "base-main", "base")
OLD = r"D:\NecroGame\claudespace\rbdoom-unified\build-mx\keep\RBDoom3BFG-pace-8.exe"
OLDMAP = os.path.join(RIG, "rbdmap-f.exe")
NEW = os.path.abspath(sys.argv[1])
only = sys.argv[2:]

def run(label, mapname, cfg, exe, *more, timeout=150):
    r = subprocess.run([PY, os.path.join(P7, "tools", "rigrun.py"), "main", label, mapname, cfg, "--exe", exe, "--timeout", str(timeout), *more], capture_output=True, text=True)
    log = os.path.join(P7, "logs", "run-main-%s.log" % label)
    text = open(log, errors="replace").read() if os.path.exists(log) and "NO console log" not in r.stdout else ""
    m = re.search(r"exit (.+?) \d+ s", r.stdout)
    return (m.group(1) if m else r.stdout.strip()[-80:]), text

def rbdmap(mapname, exe=None):
    a = [PY, os.path.join(P7, "tools", "rigmap.py"), "main", mapname] + (["--exe", exe] if exe else [])
    return subprocess.run(a, capture_output=True, text=True).stdout.strip()

def cfg(name, lines):
    open(os.path.join(SAVE, name), "w", newline="\r\n").write("\n".join(lines) + "\n")

def count(text, pat): return len(re.findall(pat, text))

# ---------------------------------------------------------------- a: a polygon of 19 edges as a moveable's clip model
def check_trm():
    os.makedirs(os.path.join(SAVE, "models"), exist_ok=True)
    shutil.copy(os.path.join(P7, "..", "phase6", "r_trm19.cm"), os.path.join(SAVE, "models", "r_trm19.cm"))
    cfg("main_trm.cfg", ["wait 30", "echo == spawn", 'spawn moveable_burgerboxclose clipmodel models/r_trm19.lwo', "wait 60", "echo == alive", "quit"])
    for tag, exe in (("old", OLD), ("new", NEW)):
        code, t = run("cm-trm-" + tag, "alphalabs4", "main_trm.cfg", exe, timeout=90)
        print("trm19 %s: exit %s; reached 'alive' %s; fallback line %d; 'too many edges' line %d" % (
            tag, code, "== alive" in t.split("== spawn")[-1] if "== spawn" in t else "no spawn",
            count(t, r"r_trm19.*bounding-box collision fallback"), count(t, r"r_trm19.*a polygon with too many edges")))

# ---------------------------------------------------------------- c: two sources with one cache name, and two spellings
def check_names():
    L = ["wait 30", "echo == first"]
    for i in range(3):
        L += ['spawn moveable_binder2', "wait 5",
              'spawn func_static model models/mapobjects/filler/binder2.ase', "wait 5",
              'spawn func_static model "models/mapobjects/Filler/BINDER2.lwo"', "wait 5",
              "echo == round %d" % i, "listCollisionModels"]
    L += ["echo == end", "quit"]
    cfg("main_names.cfg", L)
    for tag, exe in (("old", OLD), ("new", NEW)):
        code, t = run("cm-names-" + tag, "alphalabs4", "main_names.cfg", exe)
        rounds = t.split("== round ")[1:]
        per = []
        for r in rounds:
            names = re.findall(r"^\s*\d+:\s+\d+ KB\s+(\S*binder2\S*)", r, re.M | re.I)
            per.append("%d listed (%s)" % (len(names), ", ".join(sorted(set(n.lower() for n in names)))))
        print("names %s: exit %s; binder2 models after each round: %s; cache files written: %d" % (tag, code, " | ".join(per), count(t, r"Writing generated/collision\S*binder2")))

# ---------------------------------------------------------------- d: a map changed so that the plain checksum stays
T = "base_wall/lfwall2"
X, Y, Z = (1, 0, 0), (0, 1, 0), (0, 0, 1)
F = [(0, 1, Y, Z), (0, 0, Z, Y), (1, 1, Z, X), (1, 0, X, Z), (2, 1, X, Y), (2, 0, Y, X)]
def box(a, b, tex=T):
    s = "// brush\n{\n"
    for ax, hi, u, v in F:
        p = [a[0], a[1], a[2]]; p[ax] = (b if hi else a)[ax]
        q = [p[i] + 16 * u[i] for i in range(3)]; r = [p[i] + 16 * v[i] for i in range(3)]
        tu, tv = (Y, (0, 0, -1)) if ax == 0 else ((X, (0, 0, -1)) if ax == 1 else (X, (0, -1, 0)))
        s += "( %g %g %g ) ( %g %g %g ) ( %g %g %g ) %s [ %g %g %g 0 ] [ %g %g %g 0 ] 0 0.5 0.5\n" % (*q, *p, *r, tex, *tu, *tv)
    return s + "}\n"
def ent(body="", **k): return "{\n" + "".join('"%s" "%s"\n' % i for i in k.items()) + body + "}\n"
def boxmap(name, pillarTex=T, half=20, monster=False):
    r, h, t = 256, 192, 16
    w = (box((-r-t, -r-t, -t), (r+t, r+t, 0)) + box((-r-t, -r-t, h), (r+t, r+t, h+t)) + box((-r-t, -r-t, 0), (-r, r+t, h)) + box((r, -r-t, 0), (r+t, r+t, h))
         + box((-r, -r-t, 0), (r, -r, h)) + box((-r, r, 0), (r, r+t, h)) + box((-half, 100 - half, 0), (half, 100 + half, h), pillarTex))
    s = "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n// entity 0\n" + ent(w, classname="worldspawn", **{"mapversion": "220"})
    s += "// entity 1\n" + ent(classname="info_player_start", name="start", origin="0 -128 8", angle="90")
    s += "// entity 2\n" + ent(classname="light", name="l1", origin="0 0 150", light_radius="400 400 300", _color="1 1 1")
    if monster:                                               # an entity that makes the compiler write an .aas48
        s += "// entity 3\n" + ent(classname="monster_demon_imp", name="imp1", origin="-150 -150 8", angle="0")
    os.makedirs(os.path.join(SAVE, "maps"), exist_ok=True)
    open(os.path.join(SAVE, "maps", name + ".map"), "w", newline="\r\n").write(s)

def stale_line(t, name):
    # the world's brushes and polygons as the load prints them ( "collision data:" ): a pillar that is non-solid is in neither
    m = re.search(r"collision data:\s+(\d+) models\s+(\d+) vertices[^\n]*\s+(\d+) edges[^\n]*\s+(\d+) polygons[^\n]*\s+(\d+) brushes", t)
    return "out of date %d, rebuilt (writing) %d, load ms %s, polygons %s, brushes %s, missing-material lines %d" % (
            count(t, name + r"\.cm\S* is out of date"), count(t, r"writing maps/" + name + r"\.cm"),
            "/".join(re.findall(r"(\d+) msec to load collision data", t)), m.group(4) if m else "?", m.group(5) if m else "?",
            count(t, r"Couldn.t load image: textures/(textures|common)/"))

def check_stale():
    # trace from the start point north through the pillar place: fraction < 1 when the pillar is solid
    cfg("main_stale.cfg", ["wait 30", "echo == probe", "setviewpos 0 -128 76 90", "wait 5", "clipTraceTest 2000 3", "wait 5", "quit"])
    for tag, exe, mapexe in (("old", OLD, OLDMAP), ("new", NEW, None)):
        name = "main_st" + tag
        for f in os.listdir(os.path.join(BASE, "maps")):
            if f.startswith(name + "."): os.remove(os.path.join(BASE, "maps", f))
        boxmap(name)
        print("stale %s: %s" % (tag, rbdmap(name, mapexe)[:60]))
        c1, t1 = run("cm-stale-%s-1" % tag, name, "main_stale.cfg", exe)
        d1 = re.findall(r"clipTraceTest: digest (0x[0-9a-f]+)", t1)
        boxmap(name, "common/nodraw")            # all six sides of the pillar: the XOR checksum keeps its value
        c2, t2 = run("cm-stale-%s-2" % tag, name, "main_stale.cfg", exe)
        d2 = re.findall(r"clipTraceTest: digest (0x[0-9a-f]+)", t2)
        c3, t3 = run("cm-stale-%s-3" % tag, name, "main_stale.cfg", exe)
        d3 = re.findall(r"clipTraceTest: digest (0x[0-9a-f]+)", t3)
        boxmap(name, "common/nodraw", 60)        # the pillar made larger about its centre, same material: again equal values
        c4, t4 = run("cm-stale-%s-4" % tag, name, "main_stale.cfg", exe)
        d4 = re.findall(r"clipTraceTest: digest (0x[0-9a-f]+)", t4)
        print("stale %s: compiled, loaded: exit %s, %s, digest %s" % (tag, c1, stale_line(t1, name), d1))
        print("stale %s: pillar made nonsolid, not compiled: exit %s, %s, digest %s" % (tag, c2, stale_line(t2, name), d2))
        print("stale %s: loaded again: exit %s, %s, digest %s" % (tag, c3, stale_line(t3, name), d3))
        print("stale %s: pillar resized about its centre: exit %s, %s, digest %s" % (tag, c4, stale_line(t4, name), d4))

# ---------------------------------------------------------------- b: the cache of a text .cm, byte for byte, old writer against new
def check_cmb():
    cmb = os.path.join(BASE, "generated", "maps", "alphalabs4.cmb")
    keep = {}
    for tag, exe in (("old", OLD), ("new", NEW)):
        if os.path.exists(cmb): os.remove(cmb)
        code, t = run("cm-cmb-" + tag, "alphalabs4", "dig.cfg", exe, "+set", "dmap_phaseTimes", "1")
        keep[tag] = os.path.join(P7, "main", "alphalabs4-%s.cmb" % tag)
        if os.path.exists(cmb): shutil.copy2(cmb, keep[tag])
        print("cmb %s: exit %s; cache written %s (%d bytes); load phase cmb %s ms; digests %s" % (tag, code, os.path.exists(cmb), os.path.getsize(cmb) if os.path.exists(cmb) else 0,
              re.findall(r"load phase cmb (\d+)", t), re.findall(r"digest (0x[0-9a-f]+)", t)))
    if all(os.path.exists(p) for p in keep.values()):
        print("cmb: old and new cache files byte for byte equal: %s" % filecmp.cmp(keep["old"], keep["new"], shallow=False))

if __name__ == "__main__":
    checks = {"trm": check_trm, "names": check_names, "stale": check_stale, "cmb": check_cmb}
    for k, f in checks.items():
        if not only or k in only: f()
