"""mkp2fix.py: the part 2 fixtures ( names sk_* ), written into testrig/save-sk/base ( or the folder given as argument 1 ).

md5 ( text ):
  sk_mr.md5mesh / sk_mr_bend.md5anim   five joints, joint 3 a second root ( parent -1 )
  sk_fwd.md5mesh                       joint 1's parent is joint 2, a joint after it
  sk_rl.md5mesh, sk_rl3.md5mesh.swap   the four-joint chain, and a three-joint chain to put in its place during a run
glTF ( binary ), chains of joints 2 units apart with a tube of 4 vertices a joint, every vertex on its ring's joint ( 0.7 )
and the next ( 0.3 ), the rest pose the bind pose, one animation "Anim_0" ( 2 s ) turning a few joints:
  sk_gltf_j256 / sk_gltf_j257          255 and 256 skin joints: with -addorigin 256 and 257 engine joints
  sk_gltf_sp                           8 joints; POSITION and WEIGHTS_0 sparse ( ring 3's positions and ring 5's weights
                                       are only right with the sparse values applied )
  sk_gltf_mt                           8 joints; a morph target ( ring 7 moved 3 units in x ) with the mesh's default
                                       weight 0.5
and def/sk_p2.def with their model defs."""
import json, math, os, struct, sys

SAVE = sys.argv[1] if len(sys.argv) > 1 else r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"
OUT = os.path.join(SAVE, "models", "sk")
MATERIAL = "textures/base_wall/lfwall13f3"
SEG, RADIUS, RING = 8.0, 4.0, 8


def write(path, data, binary=False):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb" if binary else "w", **({} if binary else {"newline": "\n"})) as f:
        f.write(data)
    print("wrote", path, len(data), "bytes")


# ---------------------------------------------------------------- md5
def md5mesh(name, parents, path=None):
    """a tube along +z over a chain; joint i sits at z = 8 i in model space whatever its parent ( the bind pose is given
    in model space ), one ring of 8 vertices at each joint but the first, each on its joint ( 0.5 ) and the joints before
    and after ( 0.25 each ) where they exist"""
    n = len(parents)
    names = ["origin"] + ["j%03d" % i for i in range(1, n)]
    L = ["MD5Version 10\ncommandline \"sk part 2 fixture %s\"\n\nnumJoints %d\nnumMeshes 1\n\njoints {\n" % (name, n)]
    for i in range(n):
        L.append("\t\"%s\"\t%d ( 0 0 %.6f ) ( 0 0 0 )\n" % (names[i], parents[i], SEG * i))
    L.append("}\n\n")
    verts, weights, tris = [], [], []
    rings = list(range(1, n))
    for r, j in enumerate(rings):
        for k in range(RING):
            a = 2.0 * math.pi * k / RING
            pos = (RADIUS * math.cos(a), RADIUS * math.sin(a), SEG * j)
            cand = [(jj, w) for jj, w in ((j, 0.5), (j - 1, 0.25), (j + 1, 0.25)) if 0 <= jj < n]
            tot = sum(w for _, w in cand)
            first = len(weights)
            for jj, w in cand:
                weights.append((jj, w / tot, (pos[0], pos[1], pos[2] - SEG * jj)))
            verts.append(((k / RING, r / max(1, len(rings) - 1)), first, len(cand)))
    for r in range(len(rings) - 1):
        for k in range(RING):
            a, b = r * RING + k, r * RING + (k + 1) % RING
            tris += [(a, a + RING, b), (b, a + RING, b + RING)]
    L.append("mesh {\n\tshader \"%s\"\n\n\tnumverts %d\n" % (MATERIAL, len(verts)))
    for i, (st, first, cnt) in enumerate(verts):
        L.append("\tvert %d ( %.6f %.6f ) %d %d\n" % (i, st[0], st[1], first, cnt))
    L.append("\n\tnumtris %d\n" % len(tris))
    for i, t in enumerate(tris):
        L.append("\ttri %d %d %d %d\n" % (i, t[0], t[1], t[2]))
    L.append("\n\tnumweights %d\n" % len(weights))
    for i, (jj, w, off) in enumerate(weights):
        L.append("\tweight %d %d %.6f ( %.6f %.6f %.6f )\n" % (i, jj, w, off[0], off[1], off[2]))
    L.append("}\n")
    write(path or os.path.join(OUT, name + ".md5mesh"), "".join(L))


def md5anim(name, parents, numFrames=25, frameRate=24):
    n = len(parents)
    names = ["origin"] + ["j%03d" % i for i in range(1, n)]
    L = ["MD5Version 10\ncommandline \"sk part 2 fixture %s\"\n\nnumFrames %d\nnumJoints %d\nframeRate %d\nnumAnimatedComponents %d\n\nhierarchy {\n"
         % (name, numFrames, n, frameRate, n - 1)]
    for i in range(n):
        L.append("\t\"%s\"\t%d %d %d\n" % (names[i], parents[i], 0 if i == 0 else 8, max(0, i - 1)))
    L.append("}\n\nbounds {\n")
    for f in range(numFrames):
        L.append("\t( -40 -40 -40 ) ( 40 40 40 )\n")
    L.append("}\n\nbaseframe {\n")
    for i in range(n):
        L.append("\t( 0 0 %.6f ) ( 0 0 0 )\n" % (0.0 if i == 0 else SEG))
    L.append("}\n\n")
    for f in range(numFrames):
        t = f / max(1, numFrames - 1)
        vals = ["%.8f" % math.sin(0.25 * math.sin(2 * math.pi * t + i * 0.3)) for i in range(1, n)]
        L.append("frame %d {\n\t%s\n}\n\n" % (f, " ".join(vals)))
    write(os.path.join(OUT, name + ".md5anim"), "".join(L))


# ---------------------------------------------------------------- glTF
def qaxis(axis, deg):
    h = math.radians(deg) * 0.5
    s = math.sin(h)
    return [axis[0] * s, axis[1] * s, axis[2] * s, math.cos(h)]


class Bin:
    def __init__(self):
        self.data = bytearray(); self.views = []; self.accs = []

    def view(self, fmt, rows):
        while len(self.data) % 4:
            self.data.append(0)
        off = len(self.data)
        for r in rows:
            self.data += struct.pack("<" + fmt * len(r), *r)
        self.views.append({"buffer": 0, "byteOffset": off, "byteLength": len(self.data) - off})
        return len(self.views) - 1

    def acc(self, fmt, rows, ctype, typ, minmax=False, sparse=None, noView=False):
        a = {"componentType": ctype, "count": len(rows), "type": typ}
        if not noView:
            a["bufferView"] = self.view(fmt, rows)
        if minmax:
            a["min"] = [min(r[i] for r in rows) for i in range(len(rows[0]))]
            a["max"] = [max(r[i] for r in rows) for i in range(len(rows[0]))]
        if sparse:
            idx, vals = sparse
            a["sparse"] = {"count": len(idx), "indices": {"bufferView": self.view("H", [[i] for i in idx]), "componentType": 5123},
                           "values": {"bufferView": self.view(fmt, vals)}}
        self.accs.append(a)
        return len(self.accs) - 1


def glb(name, numJoints, sparse=False, morph=False):
    b = Bin()
    G = 2.0
    nodes = []
    for j in range(numJoints):
        n = {"name": "j%03d" % j, "translation": [0, 0 if j == 0 else G, 0]}
        if j + 1 < numJoints:
            n["children"] = [j + 1]
        nodes.append(n)
    # inverse bind matrices: the rest pose ( joint j at y = 2 j ), column major
    ibm = []
    for j in range(numJoints):
        m = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -G * j, 0, 1]
        ibm.append(m)
    pos, st, jo, we, idx = [], [], [], [], []
    for j in range(numJoints):
        for k in range(4):
            a = 2 * math.pi * k / 4
            pos.append([1.0 * math.cos(a), G * j, 1.0 * math.sin(a)])
            st.append([(len(pos) - 1) / 10000.0, 0.0])
            nxt = min(j + 1, numJoints - 1)
            if nxt == j:
                jo.append([j, 0, 0, 0]); we.append([1.0, 0, 0, 0])
            else:
                jo.append([j, nxt, 0, 0]); we.append([0.7, 0.3, 0, 0])
    for j in range(numJoints - 1):
        for k in range(4):
            p, q = j * 4 + k, j * 4 + (k + 1) % 4
            idx += [p, p + 4, q, q, p + 4, q + 4]
    jfmt, jtype = ("B", 5121) if numJoints <= 256 else ("H", 5123)
    attrs = {}
    if sparse:
        ring3 = [v for v in range(len(pos)) if v // 4 == 3]
        basePos = [[0.0, 0.0, 0.0] if v in ring3 else pos[v] for v in range(len(pos))]
        attrs["POSITION"] = b.acc("f", basePos, 5126, "VEC3", minmax=True, sparse=(ring3, [pos[v] for v in ring3]))
        ring5 = [v for v in range(len(pos)) if v // 4 == 5]
        baseWe = [[1.0, 0, 0, 0] if v in ring5 else we[v] for v in range(len(pos))]
        attrs["WEIGHTS_0"] = b.acc("f", baseWe, 5126, "VEC4", sparse=(ring5, [we[v] for v in ring5]))
    else:
        attrs["POSITION"] = b.acc("f", pos, 5126, "VEC3", minmax=True)
        attrs["WEIGHTS_0"] = b.acc("f", we, 5126, "VEC4")
    attrs["TEXCOORD_0"] = b.acc("f", st, 5126, "VEC2")
    attrs["JOINTS_0"] = b.acc(jfmt, jo, jtype, "VEC4")
    prim = {"attributes": attrs, "indices": b.acc("H" if len(pos) < 65536 else "I", [[i] for i in idx], 5123 if len(pos) < 65536 else 5125, "SCALAR"), "material": 0}
    mesh = {"name": "tube", "primitives": [prim]}
    if morph:
        top = numJoints - 1
        delta = [[3.0, 0.0, 0.0] if v // 4 == top else [0.0, 0.0, 0.0] for v in range(len(pos))]
        prim["targets"] = [{"POSITION": b.acc("f", delta, 5126, "VEC3", minmax=True)}]
        mesh["weights"] = [0.5]
    skin = {"joints": list(range(numJoints)), "inverseBindMatrices": b.acc("f", ibm, 5126, "MAT4")}
    # the anim: joints 1, numJoints // 2 and numJoints - 2 turn about z, 0 -> 30 -> 0 degrees
    times = [0.0, 1.0, 2.0]
    tIn = b.acc("f", [[t] for t in times], 5126, "SCALAR", minmax=True)
    samplers, channels = [], []
    for jn in sorted(set([1, numJoints // 2, max(1, numJoints - 2)])):
        samplers.append({"input": tIn, "output": b.acc("f", [qaxis([0, 0, 1], d) for d in (0, 30, 0)], 5126, "VEC4"), "interpolation": "LINEAR"})
        channels.append({"sampler": len(samplers) - 1, "target": {"node": jn, "path": "rotation"}})
    nodes.append({"name": "tube", "mesh": 0, "skin": 0})
    nodes.append({"name": "Armature", "children": [0, numJoints]})
    while len(b.data) % 4:
        b.data.append(0)
    js = {"asset": {"version": "2.0", "generator": "sk phase 7 mkp2fix.py"}, "scene": 0, "scenes": [{"nodes": [len(nodes) - 1]}],
          "nodes": nodes, "meshes": [mesh], "skins": [skin], "materials": [{"name": MATERIAL}],
          "animations": [{"name": "Anim_0", "samplers": samplers, "channels": channels}],
          "buffers": [{"byteLength": len(b.data)}], "bufferViews": b.views, "accessors": b.accs}
    jb = json.dumps(js, separators=(",", ":")).encode("utf-8")
    while len(jb) % 4:
        jb += b" "
    out = struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(jb) + 8 + len(b.data))
    out += struct.pack("<II", len(jb), 0x4E4F534A) + jb + struct.pack("<II", len(b.data), 0x004E4942) + bytes(b.data)
    write(os.path.join(OUT, name + ".glb"), out, binary=True)


md5mesh("sk_mr", [-1, 0, 1, -1, 3])
md5anim("sk_mr_bend", [-1, 0, 1, -1, 3])
md5mesh("sk_fwd", [-1, 2, 0, 2])
md5mesh("sk_rl", [-1, 0, 1, 2])
md5mesh("sk_rl3", [-1, 0, 1], path=os.path.join(OUT, "sk_rl3.md5mesh.swap"))
md5anim("sk_rl_bend", [-1, 0, 1, 2])
glb("sk_gltf_j256", 255)
glb("sk_gltf_j257", 256)
glb("sk_gltf_sp", 8, sparse=True)
glb("sk_gltf_mt", 8, morph=True)
defs = "// sk part 2 fixtures ( phase 7, agent sk ): written by phase7/sk/scripts/mkp2fix.py\n"
defs += "model sk_mr\n{\n\tmesh\tmodels/sk/sk_mr.md5mesh\n\tanim\tbend\tmodels/sk/sk_mr_bend.md5anim\n}\n\n"
defs += "model sk_mr_static\n{\n\tmesh\tmodels/sk/sk_mr.md5mesh\n}\n\n"
defs += "model sk_fwd_static\n{\n\tmesh\tmodels/sk/sk_fwd.md5mesh\n}\n\n"
defs += "model sk_rl\n{\n\tmesh\tmodels/sk/sk_rl.md5mesh\n\tanim\tbend\tmodels/sk/sk_rl_bend.md5anim\n}\n\n"
for g in ("sk_gltf_j256", "sk_gltf_j257", "sk_gltf_sp", "sk_gltf_mt"):
    defs += "model %s\n{\n\toptions -addorigin\n\tmesh models/sk/%s.glb\n\tanim idle models/sk/%s.Anim_0.glb\n}\n\n" % (g, g, g)
write(os.path.join(SAVE, "def", "sk_p2.def"), defs)
