"""skcmp_gltf.py MESH.glb ANIM.glb DUMP ENGINEFRAME [FPS]: compares a skinDump of a skinned glTF test model with the skinning
the glTF 2.0 specification defines, computed here in double precision from the files alone ( pure Python, no glTF library ).

ENGINEFRAME is the testModel frame shown ( setFrame n shows the converted anim's frame n-1, sampled at the anim's first key
time + ( n-1 ) / FPS, Model_gltf.cpp GetAnimBin; FPS 24 = gltf_animSampleRate ). The engine's space is the glTF space
turned by ComputeGlobalTransform ( idAngles( 0, 0, 90 ): ( x, y, z ) -> ( x, -z, y ), scale 1 ).

Prints what the file holds ( joints, inverse bind matrices against the rest pose, weight sums, influences, skins ) and
the largest differences: joints ( by name ) against the anim's node world transforms, the dumped bind pose against the
file's bind shape, the dumped packing against the engine's rule ( Model_gltf.cpp AppendCgltfPrimitiveToStaging ), and
the dumped skinned vertex against the specification's skinning with the file's weights."""
import json, math, struct, sys


def f32(x):
    return struct.unpack("f", struct.pack("f", x))[0]


def load_glb(path):
    data = open(path, "rb").read()
    magic, version, length = struct.unpack_from("<4sII", data, 0)
    assert magic == b"glTF" and version == 2, path
    off = 12; js = None; bin_ = None
    while off < length:
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8:off + 8 + clen]
        if ctype == 0x4E4F534A:
            js = json.loads(chunk.decode("utf-8"))
        elif ctype == 0x004E4942:
            bin_ = chunk
        off += 8 + clen
    return js, bin_


COMP = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def accessor(js, bin_, idx):
    """an accessor's values; without a bufferView the base values are zeros; a sparse part replaces the values it names"""
    a = js["accessors"][idx]
    fmt, size = COMP[a["componentType"]]
    n = NCOMP[a["type"]]

    def norm(vals):
        if a.get("normalized") and fmt != "f":
            m = {"b": 127.0, "B": 255.0, "h": 32767.0, "H": 65535.0}[fmt]
            return [max(v / m, -1.0) for v in vals]
        return vals
    out = []
    if "bufferView" in a:
        bv = js["bufferViews"][a["bufferView"]]
        stride = bv.get("byteStride", size * n)
        base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
        for i in range(a["count"]):
            out.append(norm(list(struct.unpack_from("<" + fmt * n, bin_, base + i * stride))))
    else:
        out = [[0] * n for _ in range(a["count"])]
    if "sparse" in a:
        sp = a["sparse"]
        ifmt, isize = COMP[sp["indices"]["componentType"]]
        ibv = js["bufferViews"][sp["indices"]["bufferView"]]
        vbv = js["bufferViews"][sp["values"]["bufferView"]]
        ib = ibv.get("byteOffset", 0) + sp["indices"].get("byteOffset", 0)
        vb = vbv.get("byteOffset", 0) + sp["values"].get("byteOffset", 0)
        for k in range(sp["count"]):
            i = struct.unpack_from("<" + ifmt, bin_, ib + k * isize)[0]
            out[i] = norm(list(struct.unpack_from("<" + fmt * n, bin_, vb + k * size * n)))
    return out


def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def mat_vec(a, v):
    return [sum(a[i][k] * v[k] for k in range(4)) for i in range(4)]


def col_major(m):
    return [[m[c * 4 + r] for c in range(4)] for r in range(4)]


def quat_mat(x, y, z, w):
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y), 0],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x), 0],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y), 0], [0, 0, 0, 1]]


def trs(t, r, s):
    m = quat_mat(*r)
    for i in range(3):
        for j in range(3):
            m[i][j] *= s[j]
        m[i][3] = t[i]
    return m


def node_local(n, pose=None):
    if pose is not None:
        return trs(*pose)
    if "matrix" in n:
        return col_major(n["matrix"])
    return trs(n.get("translation", [0, 0, 0]), n.get("rotation", [0, 0, 0, 1]), n.get("scale", [1, 1, 1]))


def worlds(js, poses=None):
    nodes = js["nodes"]
    parent = {}
    for i, n in enumerate(nodes):
        for c in n.get("children", []):
            parent[c] = i
    cache = {}

    def w(i):
        if i not in cache:
            loc = node_local(nodes[i], poses.get(i) if poses else None)
            cache[i] = mat_mul(w(parent[i]), loc) if i in parent else loc
        return cache[i]
    return {i: w(i) for i in range(len(nodes))}, parent


def inverse_affine(m):
    r = [[m[j][i] for j in range(3)] for i in range(3)]       # assumes a rigid or uniformly scaled rotation part
    sc = sum(m[i][0] ** 2 for i in range(3))
    r = [[x / sc for x in row] for row in r]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    return [r[0] + [t[0]], r[1] + [t[1]], r[2] + [t[2]], [0, 0, 0, 1]]


def slerp(a, b, u):
    d = sum(x * y for x, y in zip(a, b))
    if d < 0:
        b = [-x for x in b]; d = -d
    if d > 0.9995:
        q = [x + (y - x) * u for x, y in zip(a, b)]
    else:
        th = math.acos(min(1.0, d)); s = math.sin(th)
        q = [(math.sin((1 - u) * th) * x + math.sin(u * th) * y) / s for x, y in zip(a, b)]
    l = math.sqrt(sum(x * x for x in q))
    return [x / l for x in q]


def sample(js, bin_, samp, t):
    times = [v[0] for v in accessor(js, bin_, samp["input"])]
    vals = accessor(js, bin_, samp["output"])
    interp = samp.get("interpolation", "LINEAR")
    cubic = interp == "CUBICSPLINE"
    val = (lambda k: vals[k * 3 + 1]) if cubic else (lambda k: vals[k])
    if t <= times[0]:
        return val(0)
    if t >= times[-1]:
        return val(len(times) - 1)
    lo = max(k for k in range(len(times)) if times[k] <= t)
    u = (t - times[lo]) / (times[lo + 1] - times[lo])
    if interp == "STEP":
        return val(lo)
    a, b = val(lo), val(lo + 1)
    if len(a) == 4:
        return slerp(a, b, u)
    return [x + (y - x) * u for x, y in zip(a, b)]


G = [[1, 0, 0, 0], [0, 0, -1, 0], [0, 1, 0, 0], [0, 0, 0, 1]]


def orthonormal(m):
    """Model_gltf.cpp OrthonormalizeToRigidJointMat: Gram-Schmidt of the columns, translation kept, scale dropped"""
    c = [[m[r][k] for r in range(3)] for k in range(3)]
    def norm(v):
        l = math.sqrt(sum(x * x for x in v)); return [x / l for x in v]
    e0 = norm(c[0])
    d = sum(a * b for a, b in zip(e0, c[1])); e1 = norm([a - d * b for a, b in zip(c[1], e0)])
    e2 = [e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0]]
    return [[e0[0], e1[0], e2[0], m[0][3]], [e0[1], e1[1], e2[1], m[1][3]], [e0[2], e1[2], e2[2], m[2][3]], [0, 0, 0, 1]]


def main():
    meshPath, animPath, dumpPath, engineFrame = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
    fps = float(sys.argv[5]) if len(sys.argv) > 5 else 24.0
    mj, mb = load_glb(meshPath)
    aj, ab = load_glb(animPath)
    names = [n.get("name", "node%d" % i) for i, n in enumerate(mj["nodes"])]
    skins = mj.get("skins", [])
    print("%s: %d nodes, %d skins, %d meshes" % (meshPath.replace("\\", "/").split("/")[-1], len(names), len(skins), len(mj["meshes"])))
    restW, parent = worlds(mj)
    ibms = []
    for si, skin in enumerate(skins):
        sj = skin["joints"]
        ibm = [col_major(m) for m in accessor(mj, mb, skin["inverseBindMatrices"])]
        ibms.append(ibm)
        shapes = [mat_mul(restW[n], ibm[k]) for k, n in enumerate(sj)]
        spread = max(abs(shapes[k][i][j] - shapes[0][i][j]) for k in range(len(sj)) for i in range(3) for j in range(4))
        print("skin %d: joints %s ( nodes %s ); rest pose * inverse bind matrix differs between joints by %.2e%s" % (
            si, [names[n] for n in sj], sj, spread, " ( the rest pose is the bind pose )" if spread < 1e-5 else " ( the rest pose is NOT the bind pose )"))
    # the anim at the engine's sample time
    anim = aj["animations"][0]
    times = []
    for smp in anim["samplers"]:
        tt = [v[0] for v in accessor(aj, ab, smp["input"])]
        times += [tt[0], tt[-1]]
    tmin, tmax = min(times), max(times)
    t = min(tmax, max(tmin, tmin + (engineFrame - 1) / fps))
    poses = {}
    for i, n in enumerate(aj["nodes"]):
        poses[i] = [list(n.get("translation", [0, 0, 0])), list(n.get("rotation", [0, 0, 0, 1])), list(n.get("scale", [1, 1, 1]))]
    scaledNodes = set()
    for ch in anim["channels"]:
        node = ch["target"]["node"]; path = ch["target"]["path"]
        v = sample(aj, ab, anim["samplers"][ch["sampler"]], t)
        k = {"translation": 0, "rotation": 1, "scale": 2}.get(path)
        if k is not None:
            poses[node][k] = v
        if path == "scale" and max(abs(x - 1.0) for x in v) > 1e-6:
            scaledNodes.add(aj["nodes"][node].get("name", ""))
    animW, _ = worlds(aj, poses)
    animByName = {n.get("name", ""): animW[i] for i, n in enumerate(aj["nodes"])}
    print("anim: keys %.4f to %.4f s; engine frame %d samples %.4f s; nodes with a scale other than 1 there: %s" % (
        tmin, tmax, engineFrame, t, sorted(scaledNodes) or "none"))
    # the dump
    dj = {}; order = []; dv = []
    for line in open(dumpPath):
        p = line.split()
        if p and p[0] == "joint":
            m = [float(x) for x in p[3:15]]
            dj[p[2]] = [[m[0], m[1], m[2], m[3]], [m[4], m[5], m[6], m[7]], [m[8], m[9], m[10], m[11]], [0, 0, 0, 1]]
            order.append(p[2])
        elif p and p[0] == "v":
            dv.append({"v": [float(x) for x in p[2:5]], "bind": [float(x) for x in p[6:9]], "st": (float(p[10]), float(p[11])),
                       "j": [int(x) for x in p[13:17]], "w": [int(x) for x in p[18:22]]})
    print("dump: %d joints %s, %d vertices" % (len(order), order, len(dv)))
    jd = jdr = 0.0
    for name in order:
        if name not in animByName:
            continue
        e = mat_mul(G, animByName[name])
        eo = orthonormal(e)
        d = dj[name]
        jd = max(jd, max(abs(d[i][j] - e[i][j]) for i in range(3) for j in range(4)))
        jdr = max(jdr, max(abs(d[i][j] - eo[i][j]) for i in range(3) for j in range(4)))
    print("joints: largest difference against the anim's node world transforms %.2e; against them made rigid ( scale dropped ) %.2e" % (jd, jdr))
    # the file's vertices, by texture coordinate
    recs = {}
    for ni, node in enumerate(mj["nodes"]):
        if "mesh" not in node or "skin" not in node:
            continue
        si = node["skin"]; sj = skins[si]["joints"]; ibm = ibms[si]
        skinToDump = [order.index(names[n]) if names[n] in order else -1 for n in sj]
        jointW = [animByName.get(names[n], restW[n]) for n in sj]
        for prim in mj["meshes"][node["mesh"]]["primitives"]:
            at = prim["attributes"]
            pos = accessor(mj, mb, at["POSITION"]); st = accessor(mj, mb, at["TEXCOORD_0"])
            mweights = node.get("weights", mj["meshes"][node["mesh"]].get("weights", []))
            for t, target in enumerate(prim.get("targets", [])):
                if t < len(mweights) and mweights[t] != 0 and "POSITION" in target:
                    d = accessor(mj, mb, target["POSITION"])
                    pos = [[pv[c] + mweights[t] * d[v][c] for c in range(3)] for v, pv in enumerate(pos)]
                    print("morph target %d of mesh %d applied with its default weight %.3f" % (t, node["mesh"], mweights[t]))
            J0 = accessor(mj, mb, at["JOINTS_0"]); W0 = accessor(mj, mb, at["WEIGHTS_0"])
            J1 = accessor(mj, mb, at["JOINTS_1"]) if "JOINTS_1" in at else None
            W1 = accessor(mj, mb, at["WEIGHTS_1"]) if "WEIGHTS_1" in at else None
            for i in range(len(pos)):
                inf = [(J0[i][k], W0[i][k]) for k in range(4) if W0[i][k] > 0]
                if J1:
                    inf += [(J1[i][k], W1[i][k]) for k in range(4) if W1[i][k] > 0]
                p = pos[i] + [1.0]
                top = sorted(inf, key=lambda x: -x[1])[:4]
                tot = sum(w for _, w in top)
                spec = [0.0] * 4; bind4 = [0.0] * 4; eng = [0.0] * 4
                for s_, w in inf:
                    spec = [x + w * y for x, y in zip(spec, mat_vec(mat_mul(jointW[s_], ibm[s_]), p))]
                for s_, w in top:
                    bind4 = [x + w / tot * y for x, y in zip(bind4, mat_vec(mat_mul(restW[sj[s_]], ibm[s_]), p))]
                # what the engine's scheme gives with exact weights: sum_j w_j * rigid( anim_j ) * rigid( rest_j )^-1 * bind4
                b4 = mat_vec(G, bind4)
                for s_, w in top:
                    A = orthonormal(mat_mul(G, jointW[s_])); R = orthonormal(mat_mul(G, restW[sj[s_]]))
                    eng = [x + w / tot * y for x, y in zip(eng, mat_vec(mat_mul(A, inverse_affine(R)), b4))]
                # packing by the engine's rule
                tot32 = 0.0
                for _, w in top:
                    tot32 = f32(tot32 + f32(w))
                mj_, mw_ = [], []
                for s_, w in top:
                    d_ = skinToDump[s_]
                    if d_ in mj_:
                        mw_[mj_.index(d_)] = f32(mw_[mj_.index(d_)] + f32(w))
                    else:
                        mj_.append(d_); mw_.append(f32(w))
                fw = [int(f32(f32(w / tot32) * 255.0)) for w in mw_] + [0] * (4 - len(mw_))
                fj = mj_ + [0] * (4 - len(mj_))
                fw[0] += max(255 - sum(fw), 0)
                spreadV = max(abs(mat_mul(restW[sj[a]], ibm[a])[r][c] - mat_mul(restW[sj[top[0][0]]], ibm[top[0][0]])[r][c])
                              for a, _ in top for r in range(3) for c in range(4))
                key = (st[i][0], st[i][1])
                recs[key] = {"spec": mat_vec(G, spec)[:3], "bind": b4[:3], "stored": mat_vec(G, p)[:3], "eng": eng[:3], "fj": fj, "fw": fw, "n": len(inf),
                             "scaled": any(names[sj[s_]] in scaledNodes for s_, _ in inf), "cross": spreadV > 1e-5,
                             "inf": " ".join("%s:%.3f" % (names[sj[s_]], w) for s_, w in inf)}
    sums = {}
    unmatched = packBad = 0; bindMax = engMax = storedMax = 0.0
    keys = list(recs.keys())
    for d in dv:
        # texture coordinates are half floats in idDrawVert: the nearest file vertex, and its bind shape must agree
        k = min(keys, key=lambda q: (q[0] - d["st"][0]) ** 2 + (q[1] - d["st"][1]) ** 2)
        r = recs[k]
        if abs(k[0] - d["st"][0]) > 2e-4 or abs(k[1] - d["st"][1]) > 2e-4:
            unmatched += 1; continue
        bindMax = max(bindMax, max(abs(a - b) for a, b in zip(r["bind"], d["bind"])))
        storedMax = max(storedMax, max(abs(a - b) for a, b in zip(r["stored"], d["bind"])))
        engMax = max(engMax, max(abs(a - b) for a, b in zip(r["eng"], d["v"])))
        if r["fw"] != d["w"] or any(r["fj"][k] != d["j"][k] for k in range(4) if r["fw"][k] > 0):
            packBad += 1
        cls = ("%d influences" % r["n"] if r["n"] <= 4 else "5 to 8 influences") + (", a scaled joint" if r["scaled"] else "") + (
            ", joints whose rest is not their bind" if r["cross"] else "")
        e = max(abs(a - b) for a, b in zip(r["spec"], d["v"]))
        c = sums.setdefault(cls, [0, 0.0, None])
        c[0] += 1
        if e >= c[1]:
            c[1] = e; c[2] = r["inf"]
    print("bind: dumped vertex against the rest shape ( sum w * rest * IBM * v, four largest ) %.2e, against the vertex as stored ( G * v ) %.2e; %d dumped vertices not found by texture coordinate" % (bindMax, storedMax, unmatched))
    print("packing: %d of %d vertices differ from the engine's rule" % (packBad, len(dv)))
    print("skin against the engine's own scheme with exact weights ( rigid joints, rest as bind ): largest difference %.4f" % engMax)
    for cls in sorted(sums):
        n, e, inf = sums[cls]
        print("skin against the specification, %s: %d vertices, largest difference %.4f ( %s )" % (cls, n, e, inf))


main()
