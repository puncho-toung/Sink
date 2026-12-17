"""t_judge.py NEW_EXE [checks]: the checks the second opinion (phase7\\judge\\answer.md, J1 to J5) asked for.
j1  the roll-back after "contains different model", then lookups of models listed before it
j2  the map's own .cm refused, older caches beside it that agree in the plain checksum only
j3  a def-named model without a cache: built at the def's precache, or at its first spawn
j5 is in t_cm.py (check_stale, corrected).
Everything is written into testrig\\save-main and testrig\\base-main; j2 puts alphalabs4's three files back."""
import os, re, shutil, subprocess, sys
PY = sys.executable
P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
SAVE = os.path.join(RIG, "save-main", "base"); BASE = os.path.join(RIG, "base-main", "base"); SHARED = os.path.join(RIG, "base", "base")
FROZEN = r"D:\NecroGame\claudespace\rbdoom-unified\build-mx\keep\RBDoom3BFG-pace-8.exe"
BEFORE = os.path.join(P7, "bin", "main-04.exe")          # the director's fixes before the second opinion's corrections
OLDMAP = os.path.join(RIG, "rbdmap-f.exe")
NEW = os.path.abspath(sys.argv[1])
only = sys.argv[2:]

def run(label, mapname, cfg, exe, *more, timeout=150):
    r = subprocess.run([PY, os.path.join(P7, "tools", "rigrun.py"), "main", label, mapname, cfg, "--exe", exe, "--timeout", str(timeout), *more], capture_output=True, text=True)
    log = os.path.join(P7, "logs", "run-main-%s.log" % label)
    text = open(log, errors="replace").read() if os.path.exists(log) and "NO console log" not in r.stdout else ""
    m = re.search(r"exit (.+?) \d+ s", r.stdout)
    return (m.group(1) if m else r.stdout.strip()[-80:]), text
def cfg(name, lines): open(os.path.join(SAVE, name), "w", newline="\r\n").write("\n".join(lines) + "\n")
def count(text, pat): return len(re.findall(pat, text))
def rbdmap(mapname, exe=None):
    return subprocess.run([PY, os.path.join(P7, "tools", "rigmap.py"), "main", mapname] + (["--exe", exe] if exe else []), capture_output=True, text=True).stdout.strip()

def check_j1():
    os.makedirs(os.path.join(SAVE, "models"), exist_ok=True)
    t = open(os.path.join(P7, "..", "phase6", "r_trm19.cm")).read().replace("models/r_trm19.lwo", "models/main_other.lwo")
    open(os.path.join(SAVE, "models", "main_j1.cm"), "w", newline="\n").write(t)      # a model's own .cm that holds another name
    cfg("main_j1.cfg", ["wait 30", "spawn moveable_binder2", "wait 10", "echo == j1", "spawn func_static model models/main_j1.lwo", "wait 10",
                        "echo == after", "spawn moveable_binder2", "wait 10", "spawn func_static model models/mapobjects/filler/binder2.lwo", "wait 10",
                        "listCollisionModels", "echo == end", "quit"])
    for tag, exe in (("frozen", FROZEN), ("before", BEFORE), ("new", NEW)):
        code, t = run("j1-" + tag, "alphalabs4", "main_j1.cfg", exe, timeout=100)
        print("j1 %s: exit %s; warning 'contains different model' %d; reached the end %s; models listed %d" % (
            tag, code, count(t, "contains different model"), "== end" in t, count(t, r"(?m)^\s*\d+:\s+\d+ KB")))

def check_j2():
    files = [("maps", "alphalabs4.cm"), ("generated/maps", "alphalabs4.cmb"), ("generated/maps", "alphalabs4.bcm")]
    def restore():
        for d, f in files: shutil.copy2(os.path.join(SHARED, d, f), os.path.join(BASE, d, f))
    try:
        for tag, exe in (("before", BEFORE), ("new", NEW)):
            restore()
            p = os.path.join(BASE, "maps", "alphalabs4.cm")
            s = open(p, "rb").read()
            m = re.match(rb'CM "1\.00"\s+(\d+)', s)
            # the map's own .cm, made from another state of the map: neither the joined nor the plain value
            open(p, "wb").write(s[:m.start(1)] + b"12345" + s[m.end(1):])
            code, t = run("j2-" + tag, "alphalabs4", "dig.cfg", exe, timeout=400)
            print("j2 %s: exit %s; .cm was %s; 'out of date' lines %d; rebuilt (writing maps/alphalabs4.cm) %d; load %s ms; %s" % (
                tag, code, m.group(1).decode(), count(t, "is out of date"), count(t, r"writing maps/alphalabs4\.cm"),
                "/".join(re.findall(r"(\d+) msec to load collision data", t)), re.findall(r"clipTraceTest: digest (0x[0-9a-f]+)", t)))
    finally:
        restore()


def gbox(name, half):
    """models/NAME.gltf with NAME.bin beside it: a box of 12 triangles"""
    import json, struct
    faces = [((1, 0, 0), (0, 1, 0), (0, 0, 1)), ((-1, 0, 0), (0, 0, 1), (0, 1, 0)), ((0, 1, 0), (0, 0, 1), (1, 0, 0)),
             ((0, -1, 0), (1, 0, 0), (0, 0, 1)), ((0, 0, 1), (1, 0, 0), (0, 1, 0)), ((0, 0, -1), (0, 1, 0), (1, 0, 0))]
    pos = []; nrm = []; uv = []; idx = []
    for n, u, v in faces:
        b = len(pos)
        for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            pos.append(tuple(half * (n[i] + su * u[i] + sv * v[i]) for i in range(3))); nrm.append(n); uv.append(((su + 1) / 2, (sv + 1) / 2))
        idx += [b, b + 1, b + 2, b, b + 2, b + 3]
    data = b"".join(struct.pack("<3f", *p) for p in pos) + b"".join(struct.pack("<3f", *p) for p in nrm) + b"".join(struct.pack("<2f", *p) for p in uv) + struct.pack("<%dH" % len(idx), *idx)
    nv, ni = len(pos), len(idx)
    os.makedirs(os.path.join(SAVE, "models"), exist_ok=True)
    open(os.path.join(SAVE, "models", name + ".bin"), "wb").write(data)
    g = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"name": "Scene", "nodes": [0]}], "nodes": [{"mesh": 0, "name": "box"}],
         "meshes": [{"name": "box", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
         "materials": [{"name": "textures/base_wall/lfwall2"}], "buffers": [{"uri": name + ".bin", "byteLength": len(data)}],
         "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": nv * 12, "target": 34962}, {"buffer": 0, "byteOffset": nv * 12, "byteLength": nv * 12, "target": 34962},
                         {"buffer": 0, "byteOffset": nv * 24, "byteLength": nv * 8, "target": 34962}, {"buffer": 0, "byteOffset": nv * 32, "byteLength": ni * 2, "target": 34963}],
         "accessors": [{"bufferView": 0, "componentType": 5126, "count": nv, "type": "VEC3", "min": [-half] * 3, "max": [half] * 3},
                       {"bufferView": 1, "componentType": 5126, "count": nv, "type": "VEC3"}, {"bufferView": 2, "componentType": 5126, "count": nv, "type": "VEC2"},
                       {"bufferView": 3, "componentType": 5123, "count": ni, "type": "SCALAR"}]}
    open(os.path.join(SAVE, "models", name + ".gltf"), "w").write(json.dumps(g))
    for root in (SAVE, BASE):                                          # no cache of an earlier run
        for sub in ("generated/collision/models", "generated/rendermodels/models"):
            d = os.path.join(root, sub)
            if os.path.isdir(d):
                for f in os.listdir(d):
                    if f.lower().startswith(name): os.remove(os.path.join(d, f))

def check_j3():
    os.makedirs(os.path.join(SAVE, "def"), exist_ok=True)
    open(os.path.join(SAVE, "def", "main_p7.def"), "w", newline="\r\n").write(
        'entityDef main_p7_dropped {\n\t"spawnclass" "idMoveable"\n\t"model" "models/main_p7box.gltf"\n\t"density" "0.05"\n\t"friction" "0.5"\n\t"bouncyness" "0.2"\n}\n'
        'entityDef main_p7_holder {\n\t"spawnclass" "idStaticEntity"\n\t"model" "models/mapobjects/filler/binder2.lwo"\n\t"def_drop" "main_p7_dropped"\n}\n')
    cfg("main_j3.cfg", ["wait 30", "echo == holder", "spawn main_p7_holder", "wait 30", "echo == dropped", "spawn main_p7_dropped", "wait 30", "echo == end", "listCollisionModels", "quit"])
    for tag, exe in (("frozen", FROZEN), ("new", NEW)):
        gbox("main_p7box", 16)
        code, t = run("j3-" + tag, "alphalabs4", "main_j3.cfg", exe)
        parts = re.split(r"== (holder|dropped|end)", t)
        where = [parts[i] for i in range(1, len(parts) - 1, 2) if re.search(r"Writing generated/collision\S*main_p7box", parts[i + 1])]
        print("j3 %s: exit %s; the model's cache was written after the line: %s; listed %s; unknown-def errors %d" % (
            tag, code, where or "never", re.findall(r"(?m)^\s*\d+:\s+\d+ KB\s+(\S*main_p7box\S*)", t), count(t, r"(?i)unknown entity|Couldn't find entity def|cannot load collision model")))

def check_aas():
    """N-1: an .aas says what map it was made from; a load refuses it when the map changed in a way the plain checksum cannot see"""
    sys.path.insert(0, os.path.join(P7, "main"))
    import t_cm
    def aas_lines(t, name):
        return "AAS loaded %d, AAS 'out of date' %d, AAS parse errors %d, collision 'out of date' %d" % (
            count(t, r"loading maps/%s\.aas48" % name) - count(t, r"AAS file 'maps/%s\.aas48' is out of date" % name) - count(t, r"(?i)%s\.aas48.*(bad token|has no map file CRC|Not an AAS)" % name),
            count(t, r"AAS file 'maps/%s\.aas\d+' is out of date" % name), count(t, r"(?i)%s\.aas\d+.*(bad token|Not an AAS)" % name), count(t, name + r"\.cm\S* is out of date"))
    cfg("main_aas.cfg", ["wait 30", "echo == up", "wait 10", "quit"])
    for tag, mapexe in (("newcompiler", None), ("oldcompiler", OLDMAP)):
        name = "main_aas" + tag[:3]
        for f in os.listdir(os.path.join(BASE, "maps")):
            if f.startswith(name + "."): os.remove(os.path.join(BASE, "maps", f))
        t_cm.boxmap(name, monster=True)
        print("aas %s: %s" % (tag, rbdmap(name, mapexe)[:44]))
        p = os.path.join(BASE, "maps", name + ".aas48")
        head = open(p, "rb").read(256).decode("latin1") if os.path.exists(p) else ""
        print("aas %s: .aas48 written %s, %d bytes; made-from comment in its first 256 bytes: %s" % (tag, os.path.exists(p), os.path.getsize(p) if os.path.exists(p) else 0, "// made from:" in head))
        c, t = run("aas-%s-1" % tag, name, "main_aas.cfg", NEW)
        print("aas %s: map as compiled, new exe: exit %s; %s" % (tag, c, aas_lines(t, name)))
        if mapexe is None:
            c, t = run("aas-%s-1f" % tag, name, "main_aas.cfg", FROZEN)
            print("aas %s: map as compiled, frozen exe (an older reader): exit %s; %s" % (tag, c, aas_lines(t, name)))
            rbdmap(name, mapexe)                                   # the frozen exe rewrote the .cm: compile again for the next step
        t_cm.boxmap(name, "common/nodraw", monster=True)           # the pillar non-solid on all six sides: the plain checksum keeps its value
        c, t = run("aas-%s-2" % tag, name, "main_aas.cfg", NEW)
        print("aas %s: pillar made non-solid, not compiled, new exe: exit %s; %s" % (tag, c, aas_lines(t, name)))

checks = {"j1": check_j1, "j2": check_j2, "j3": check_j3, "aas": check_aas}
for k, f in checks.items():
    if not only or k in only: f()
