"""t_gltf.py EXE TAG: a .gltf with its .bin beside it, as a func_static's collision model.
1 first load (cache written)  2 second load (cache taken)  3 the .bin alone replaced by a larger box, newer than the .gltf.
Step 3 must build the collision model again. Everything is written into testrig\\save-main and testrig\\base-main."""
import json, os, re, struct, subprocess, sys, time
PY = sys.executable
P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
SAVE = os.path.join(RIG, "save-main", "base"); BASE = os.path.join(RIG, "base-main", "base")
exe, tag = os.path.abspath(sys.argv[1]), sys.argv[2]
NAME = "main_gbox"

def write_bin(half, mtime):
    faces = [((1, 0, 0), (0, 1, 0), (0, 0, 1)), ((-1, 0, 0), (0, 0, 1), (0, 1, 0)), ((0, 1, 0), (0, 0, 1), (1, 0, 0)),
             ((0, -1, 0), (1, 0, 0), (0, 0, 1)), ((0, 0, 1), (1, 0, 0), (0, 1, 0)), ((0, 0, -1), (0, 1, 0), (1, 0, 0))]
    pos = []; nrm = []; uv = []; idx = []
    for n, u, v in faces:
        b = len(pos)
        for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            pos.append(tuple(half * (n[i] + su * u[i] + sv * v[i]) for i in range(3))); nrm.append(n); uv.append(((su + 1) / 2, (sv + 1) / 2))
        idx += [b, b + 1, b + 2, b, b + 2, b + 3]
    data = b"".join(struct.pack("<3f", *p) for p in pos) + b"".join(struct.pack("<3f", *p) for p in nrm) + b"".join(struct.pack("<2f", *p) for p in uv) + struct.pack("<%dH" % len(idx), *idx)
    p = os.path.join(SAVE, "models", NAME + ".bin")
    open(p, "wb").write(data); os.utime(p, (mtime, mtime))
    return len(pos), len(idx), len(data), half

def write_gltf(nv, ni, nbytes, half, mtime):
    g = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"name": "Scene", "nodes": [0]}], "nodes": [{"mesh": 0, "name": "box"}],
         "meshes": [{"name": "box", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
         "materials": [{"name": "textures/base_wall/lfwall2"}],
         "buffers": [{"uri": NAME + ".bin", "byteLength": nbytes}],
         "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": nv * 12, "target": 34962}, {"buffer": 0, "byteOffset": nv * 12, "byteLength": nv * 12, "target": 34962},
                         {"buffer": 0, "byteOffset": nv * 24, "byteLength": nv * 8, "target": 34962}, {"buffer": 0, "byteOffset": nv * 32, "byteLength": ni * 2, "target": 34963}],
         "accessors": [{"bufferView": 0, "componentType": 5126, "count": nv, "type": "VEC3", "min": [-half] * 3, "max": [half] * 3},
                       {"bufferView": 1, "componentType": 5126, "count": nv, "type": "VEC3"}, {"bufferView": 2, "componentType": 5126, "count": nv, "type": "VEC2"},
                       {"bufferView": 3, "componentType": 5123, "count": ni, "type": "SCALAR"}]}
    p = os.path.join(SAVE, "models", NAME + ".gltf")
    open(p, "w").write(json.dumps(g)); os.utime(p, (mtime, mtime))

def clean():
    for root in (SAVE, BASE):
        for sub in ("generated/collision/models", "generated/rendermodels/models"):
            d = os.path.join(root, sub)
            if os.path.isdir(d):
                for f in os.listdir(d):
                    if f.lower().startswith(NAME): os.remove(os.path.join(d, f))

def run(step):
    label = "gltf-%s-%d" % (tag, step)
    r = subprocess.run([PY, os.path.join(P7, "tools", "rigrun.py"), "main", label, "alphalabs4", "main_gltf.cfg", "--exe", exe, "--timeout", "150"], capture_output=True, text=True)
    t = open(os.path.join(P7, "logs", "run-main-%s.log" % label), errors="replace").read()
    listed = re.findall(r"^\s*\d+:\s+(\d+) KB\s+(\S*%s\S*)" % NAME, t, re.M)
    return "exit %s; cache written %d; listed %s; warnings about it %d" % (re.search(r"exit (.+?) \d+ s", r.stdout).group(1), len(re.findall(r"Writing generated/collision\S*" + NAME, t)), listed,
                                                                          len(re.findall(r"WARNING.*" + NAME, t)))

os.makedirs(os.path.join(SAVE, "models"), exist_ok=True)
open(os.path.join(SAVE, "main_gltf.cfg"), "w", newline="\r\n").write("wait 30\nspawn func_static model models/%s.gltf\nwait 20\nlistCollisionModels\nwait 5\nquit\n" % NAME)
now = int(time.time())
clean()
write_gltf(*write_bin(16, now - 3000), now - 2000)                 # the .gltf newer than its .bin
print(tag, "1 first load:           ", run(1))
print(tag, "2 second load:          ", run(2))
write_bin(40, now - 1000)                                           # the .bin alone changes and is now the newest
print(tag, "3 .bin replaced (larger):", run(3))
print(tag, "4 load again:           ", run(4))
