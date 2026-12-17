"""mkgltf.py: writes two skinned glTF test models ( .glb ) and their model defs into testrig/save-sk/base ( names sk_* ).

Both: eight joints ( sk_root, sk_a .. sk_e along +y, 10 apart; sk_side on sk_a, sk_fin on sk_b ), listed in the nodes
array children first and in the skins in a shuffled order; two meshes with two skins ( a tube on skin 0, eight joints in
another order; a small card on skin 1, three joints ); one animation "Anim_0" ( 2 s, keys every 0.5 s: sk_a turns about
z, sk_b about x, sk_root moves along x ).
  sk_gltf_a.glb: the rest pose is the bind pose ( every inverse bind matrix is the inverse of its joint's rest world
                 transform ); tube rings with 1, 2, 3, 4, 5, 8 and 3 influences ( JOINTS_1 / WEIGHTS_1 past four ), weights
                 of 1/3 and 1/6; sk_side's scale goes to 1.5 in the anim.
  sk_gltf_b.glb: the same model whose rest pose is not its bind pose: sk_b's node is turned 30 degrees about z, its
                 inverse bind matrices are those of the unturned bind pose; four influences at most; no scale key.
Every vertex has its own texture coordinate ( u = vertex / 1000, v = mesh / 10 ) so a script can find it in a dump."""
import json, math, os, struct

SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"
MATERIAL = "textures/base_wall/lfwall13f3"
JOINTS = ["sk_root", "sk_a", "sk_b", "sk_c", "sk_d", "sk_e", "sk_side", "sk_fin"]
PARENT = {"sk_root": None, "sk_a": "sk_root", "sk_b": "sk_a", "sk_c": "sk_b", "sk_d": "sk_c", "sk_e": "sk_d",
          "sk_side": "sk_a", "sk_fin": "sk_b"}
REST_T = {"sk_root": [0, 0, 0], "sk_a": [0, 10, 0], "sk_b": [0, 10, 0], "sk_c": [0, 10, 0], "sk_d": [0, 10, 0],
          "sk_e": [0, 10, 0], "sk_side": [5, 0, 0], "sk_fin": [-5, 0, 0]}
NODE_ORDER = ["sk_e", "sk_d", "sk_fin", "sk_c", "sk_side", "sk_b", "sk_a", "sk_root"]          # children first
SKIN0 = ["sk_c", "sk_side", "sk_root", "sk_e", "sk_a", "sk_fin", "sk_d", "sk_b"]
SKIN1 = ["sk_fin", "sk_side", "sk_a"]


def qaxis(axis, deg):
    h = math.radians(deg) * 0.5
    s = math.sin(h)
    return [axis[0] * s, axis[1] * s, axis[2] * s, math.cos(h)]


def qmat(q):
    x, y, z, w = q
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y), 0],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x), 0],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y), 0], [0, 0, 0, 1]]


def mmul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def trs(t, q):
    m = qmat(q)
    for i in range(3):
        m[i][3] = t[i]
    return m


def inv_rigid(m):
    r = [[m[j][i] for j in range(3)] for i in range(3)]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    return [r[0] + [t[0]], r[1] + [t[1]], r[2] + [t[2]], [0, 0, 0, 1]]


def world(name, rot):
    loc = trs(REST_T[name], rot.get(name, [0, 0, 0, 1]))
    p = PARENT[name]
    return mmul(world(p, rot), loc) if p else loc


def colmajor(m):
    return [m[r][c] for c in range(4) for r in range(4)]


class Bin:
    def __init__(self):
        self.data = bytearray(); self.views = []; self.accs = []

    def add(self, fmt, rows, ctype, typ, target=None, minmax=False):
        while len(self.data) % 4:
            self.data.append(0)
        off = len(self.data)
        for r in rows:
            self.data += struct.pack("<" + fmt * len(r), *r)
        view = {"buffer": 0, "byteOffset": off, "byteLength": len(self.data) - off}
        if target:
            view["target"] = target
        self.views.append(view)
        acc = {"bufferView": len(self.views) - 1, "componentType": ctype, "count": len(rows), "type": typ}
        if minmax:
            acc["min"] = [min(r[i] for r in rows) for i in range(len(rows[0]))]
            acc["max"] = [max(r[i] for r in rows) for i in range(len(rows[0]))]
        self.accs.append(acc)
        return len(self.accs) - 1


def tube_influences(y, capFour):
    table = {0: [("sk_root", 1.0)],
             5: [("sk_root", 0.5), ("sk_a", 0.5)],
             10: [("sk_a", 0.6), ("sk_root", 0.2), ("sk_b", 0.2)],
             15: [("sk_a", 1 / 3), ("sk_b", 1 / 3), ("sk_root", 1 / 6), ("sk_c", 1 / 6)],
             20: [("sk_b", 0.4), ("sk_a", 0.2), ("sk_c", 0.2), ("sk_root", 0.1), ("sk_side", 0.1)],
             25: [("sk_b", 0.25), ("sk_c", 0.2), ("sk_a", 0.15), ("sk_d", 0.12), ("sk_root", 0.1), ("sk_side", 0.08),
                  ("sk_fin", 0.06), ("sk_e", 0.04)],
             30: [("sk_c", 0.7), ("sk_b", 0.2), ("sk_d", 0.1)]}
    inf = table[y]
    if capFour and len(inf) > 4:
        inf = sorted(inf, key=lambda x: -x[1])[:4]
        tot = sum(w for _, w in inf)
        inf = [(j, w / tot) for j, w in inf]
    return inf


def build(name, restRot, bindRot, capFour, scaleKey):
    b = Bin()
    meshes, nodesExtra = [], []
    restW = {j: world(j, restRot) for j in JOINTS}
    bindW = {j: world(j, bindRot) for j in JOINTS}
    skins = []
    for sj in (SKIN0, SKIN1):
        ibm = [colmajor(inv_rigid(bindW[j])) for j in sj]
        skins.append({"joints": [NODE_ORDER.index(j) for j in sj], "inverseBindMatrices": b.add("f", ibm, 5126, "MAT4")})
    # bind-space vertices: the mesh as it is in the bind pose ( model space ), as an exporter writes it
    for mi, (skinJoints, shape) in enumerate(((SKIN0, "tube"), (SKIN1, "card"))):
        pos, st, j0, w0, j1, w1, idx = [], [], [], [], [], [], []
        if shape == "tube":
            for r, y in enumerate([0, 5, 10, 15, 20, 25, 30]):
                for k in range(8):
                    a = 2 * math.pi * k / 8
                    pos.append([2.0 * math.cos(a), float(y), 2.0 * math.sin(a)])
                    inf = tube_influences(y, capFour)
                    ji = [skinJoints.index(j) for j, _ in inf] + [0] * (8 - len(inf))
                    wi = [w for _, w in inf] + [0.0] * (8 - len(inf))
                    j0.append(ji[:4]); w0.append(wi[:4]); j1.append(ji[4:]); w1.append(wi[4:])
            for r in range(6):
                for k in range(8):
                    p, q = r * 8 + k, r * 8 + (k + 1) % 8
                    idx += [p, p + 8, q, q, p + 8, q + 8]
        else:
            # a card between sk_a and sk_side: x 2..8, y 8..12
            infs = [[("sk_a", 1.0)], [("sk_a", 0.6), ("sk_side", 0.4)], [("sk_side", 0.5), ("sk_fin", 0.5)], [("sk_side", 1.0)]]
            for c in range(4):
                for yy in (8.0, 12.0):
                    pos.append([2.0 + 2.0 * c, yy, 0.0])
                    inf = infs[c]
                    ji = [skinJoints.index(j) for j, _ in inf] + [0] * (4 - len(inf))
                    wi = [w for _, w in inf] + [0.0] * (4 - len(inf))
                    j0.append(ji); w0.append(wi)
            for c in range(3):
                p = c * 2
                idx += [p, p + 1, p + 2, p + 2, p + 1, p + 3]
        for i in range(len(pos)):
            st.append([i / 1000.0, mi / 10.0])
        attrs = {"POSITION": b.add("f", pos, 5126, "VEC3", 34962, True), "TEXCOORD_0": b.add("f", st, 5126, "VEC2", 34962),
                 "JOINTS_0": b.add("B", j0, 5121, "VEC4", 34962), "WEIGHTS_0": b.add("f", w0, 5126, "VEC4", 34962)}
        if shape == "tube" and not capFour:
            attrs["JOINTS_1"] = b.add("B", j1, 5121, "VEC4", 34962)
            attrs["WEIGHTS_1"] = b.add("f", w1, 5126, "VEC4", 34962)
        meshes.append({"name": shape, "primitives": [{"attributes": attrs, "indices": b.add("H", [[i] for i in idx], 5123, "SCALAR", 34963), "material": 0}]})
    # the animation
    times = [0.0, 0.5, 1.0, 1.5, 2.0]
    tIn = b.add("f", [[t] for t in times], 5126, "SCALAR", None, True)
    samplers, channels = [], []

    def chan(node, path, rows):
        samplers.append({"input": tIn, "output": b.add("f", rows, 5126, "VEC4" if path == "rotation" else "VEC3"), "interpolation": "LINEAR"})
        channels.append({"sampler": len(samplers) - 1, "target": {"node": NODE_ORDER.index(node), "path": path}})
    chan("sk_a", "rotation", [qaxis([0, 0, 1], d) for d in (0, 20, 40, 20, 0)])
    chan("sk_b", "rotation", [qaxis([1, 0, 0], d) for d in (0, -25, -50, -25, 0)])
    chan("sk_root", "translation", [[x, 0, 0] for x in (0, 1.5, 3, 1.5, 0)])
    if scaleKey:
        chan("sk_side", "scale", [[s, s, s] for s in (1, 1.25, 1.5, 1.25, 1)])
    nodes = []
    for j in NODE_ORDER:
        n = {"name": j, "translation": REST_T[j]}
        if j in restRot:
            n["rotation"] = restRot[j]
        kids = [NODE_ORDER.index(c) for c in JOINTS if PARENT[c] == j]
        if kids:
            n["children"] = kids
        nodes.append(n)
    nodes.append({"name": "tube", "mesh": 0, "skin": 0})
    nodes.append({"name": "card", "mesh": 1, "skin": 1})
    nodes.append({"name": "Armature", "children": [NODE_ORDER.index("sk_root"), len(NODE_ORDER), len(NODE_ORDER) + 1]})
    while len(b.data) % 4:
        b.data.append(0)
    js = {"asset": {"version": "2.0", "generator": "sk phase 7 mkgltf.py"}, "scene": 0,
          "scenes": [{"nodes": [len(nodes) - 1]}], "nodes": nodes, "meshes": meshes, "skins": skins,
          "materials": [{"name": MATERIAL}], "animations": [{"name": "Anim_0", "samplers": samplers, "channels": channels}],
          "buffers": [{"byteLength": len(b.data)}], "bufferViews": b.views, "accessors": b.accs}
    jb = json.dumps(js, separators=(",", ":")).encode("utf-8")
    while len(jb) % 4:
        jb += b" "
    out = struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(jb) + 8 + len(b.data))
    out += struct.pack("<II", len(jb), 0x4E4F534A) + jb + struct.pack("<II", len(b.data), 0x004E4942) + bytes(b.data)
    path = os.path.join(SAVE, "models", "sk", name + ".glb")
    open(path, "wb").write(out)
    print("wrote", path, len(out), "bytes")


build("sk_gltf_a", {"sk_side": qaxis([0, 1, 0], 45)}, {"sk_side": qaxis([0, 1, 0], 45)}, False, True)
build("sk_gltf_b", {"sk_side": qaxis([0, 1, 0], 45), "sk_b": qaxis([0, 0, 1], 30)}, {"sk_side": qaxis([0, 1, 0], 45)}, True, False)
defs = """// sk glTF test fixtures ( phase 7, agent sk ): written by phase7/sk/scripts/mkgltf.py
model sk_gltf_a
{
	options -addorigin
	mesh models/sk/sk_gltf_a.glb
	anim idle models/sk/sk_gltf_a.Anim_0.glb
}

model sk_gltf_b
{
	options -addorigin
	mesh models/sk/sk_gltf_b.glb
	anim idle models/sk/sk_gltf_b.Anim_0.glb
}
"""
open(os.path.join(SAVE, "def", "sk_gltf.def"), "w", newline="\n").write(defs)
print("wrote def/sk_gltf.def")
