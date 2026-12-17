"""skcmp_md5.py MESH ANIM DUMP [FRAME]: compares a skinDump of an md5 test model ( Anim_Testmodel.cpp, selftest ) with what
its .md5mesh and .md5anim say, computed here in double precision from the text alone.

Checks, each printed with its count or its largest difference:
  joints    the dumped model-space joints against the anim's frame FRAME ( 0-based file frame; default: the frame whose
            joints are nearest, printed ); setFrame n shows file frame n-1, setFrame 1 the base frame ( GetSingleFrame( 0 ) )
  bind      the dumped bind-pose vertex against the mesh's weights on the mesh's joints
  packing   the dumped joint indexes and byte weights against the engine's rule ( Model_md5.cpp ParseMesh: the four
            largest weights, stable for ties, renormalised, Ftob of w * 255 in float, sorted, the remainder to the first )
  skin      the dumped skinned vertex against the file's skinning with the packed weights ( should agree to float
            precision ), and against the file's exact skinning with every weight ( the loss of the four-weight, 8-bit packing )
Vertices past the mesh's count are the mirror-seam copies R_DuplicateMirroredVertexes appends: each is matched to the
source vertex with its bind position."""
import math, re, struct, sys


def f32(x):
    return struct.unpack("f", struct.pack("f", x))[0]


def calc_w(x, y, z):
    return math.sqrt(abs(1.0 - (x * x + y * y + z * z)))


def quat_std_mat(x, y, z, w):
    """the rotation idJointMat holds for the idQuat ( x y z w ): idQuat::ToMat3 is the standard matrix of ( x y z w ),
    idJointMat::SetRotation stores its transpose, so a vector is turned by the standard matrix of the conjugate"""
    x, y, z = -x, -y, -z
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]]


def mmul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def mvec(a, v):
    return [sum(a[i][k] * v[k] for k in range(3)) for i in range(3)]


def transpose(a):
    return [[a[j][i] for j in range(3)] for i in range(3)]


def tokens(path):
    text = open(path).read()
    text = re.sub(r"//[^\n]*", "", text)
    return re.findall(r'"[^"]*"|[^\s()]+', text)


def parse_mesh(path):
    t = tokens(path)
    i = t.index("numJoints")
    nj = int(t[i + 1])
    i = t.index("joints") + 2
    joints = []
    for _ in range(nj):
        name = t[i].strip('"'); parent = int(t[i + 1])
        pos = [float(t[i + 2]), float(t[i + 3]), float(t[i + 4])]
        q = [float(t[i + 5]), float(t[i + 6]), float(t[i + 7])]
        joints.append((name, parent, pos, q))
        i += 8
    i = t.index("numverts", i)
    nv = int(t[i + 1]); i += 2
    verts = []
    for _ in range(nv):
        verts.append((float(t[i + 2]), float(t[i + 3]), int(t[i + 4]), int(t[i + 5])))
        i += 6
    i = t.index("numweights", i)
    nw = int(t[i + 1]); i += 2
    weights = []
    for _ in range(nw):
        weights.append((int(t[i + 2]), float(t[i + 3]), [float(t[i + 4]), float(t[i + 5]), float(t[i + 6])]))
        i += 7
    return joints, verts, weights


def parse_anim(path):
    t = tokens(path)
    nf = int(t[t.index("numFrames") + 1]); nj = int(t[t.index("numJoints") + 1])
    nc = int(t[t.index("numAnimatedComponents") + 1])
    i = t.index("hierarchy") + 2
    hier = []
    for _ in range(nj):
        hier.append((t[i].strip('"'), int(t[i + 1]), int(t[i + 2]), int(t[i + 3])))
        i += 4
    i = t.index("baseframe") + 2
    base = []
    for _ in range(nj):
        base.append(([float(x) for x in t[i:i + 3]], [float(x) for x in t[i + 3:i + 6]]))
        i += 6
    frames = []
    for f in range(nf):
        i = t.index("frame", i) + 3
        frames.append([float(x) for x in t[i:i + nc]])
        i += nc
    return hier, base, frames


def anim_world(hier, base, frame):
    """model-space ( R, t ) of every joint for one frame; frame None = the base frame"""
    out = []
    for j, (name, parent, flags, start) in enumerate(hier):
        tv = list(base[j][0]); q = list(base[j][1])
        if frame is not None:
            k = start
            for bit, (arr, idx) in zip(range(6), [(tv, 0), (tv, 1), (tv, 2), (q, 0), (q, 1), (q, 2)]):
                if flags & (1 << bit):
                    arr[idx] = frame[k]; k += 1
        R = quat_std_mat(q[0], q[1], q[2], calc_w(*q))
        if parent < 0:
            out.append((R, tv))
        else:
            PR, Pt = out[parent]
            out.append((mmul(PR, R), [a + b for a, b in zip(mvec(PR, tv), Pt)]))
    return out


def parse_dump(path):
    joints, verts = {}, []
    for line in open(path):
        p = line.split()
        if not p:
            continue
        if p[0] == "joint":
            m = [float(x) for x in p[3:15]]
            joints[int(p[1])] = (p[2], [[m[0], m[1], m[2]], [m[4], m[5], m[6]], [m[8], m[9], m[10]]], [m[3], m[7], m[11]])
        elif p[0] == "v":
            verts.append({"v": [float(x) for x in p[2:5]], "bind": [float(x) for x in p[6:9]],
                          "st": [float(p[10]), float(p[11])], "j": [int(x) for x in p[13:17]], "w": [int(x) for x in p[18:22]]})
    return joints, verts


def pack(ws):
    """Model_md5.cpp ParseMesh's packing of one vertex: ws = [ ( joint, weight ) ] in file order"""
    top = []
    for jt, w in ws:
        w = f32(w)
        pos = len(top)
        while pos > 0 and w > top[pos - 1][1]:
            pos -= 1
        if pos < 4:
            top.insert(pos, (jt, w)); top = top[:4]
    used = 0.0
    for _, w in top:
        used = f32(used + w)
    if used <= 0.0:
        used = 1.0
    fw = [0, 0, 0, 0]; fj = [0, 0, 0, 0]
    for k, (jt, w) in enumerate(top):
        fw[k] = min(255, max(0, int(f32(f32(w / used) * 255.0)))); fj[k] = jt
    for k in range(3):
        for l in range(k + 1, 4):
            if fw[l] > fw[k]:
                fw[k], fw[l] = fw[l], fw[k]; fj[k], fj[l] = fj[l], fj[k]
    fw[0] += max(255 - fw[0] - fw[1] - fw[2] - fw[3], 0)
    return fj, fw


def main():
    mesh, anim, dump = sys.argv[1:4]
    want = int(sys.argv[4]) if len(sys.argv) > 4 else None
    mj, mv, mw = parse_mesh(mesh)
    hier, base, frames = parse_anim(anim)
    dj, dv = parse_dump(dump)
    print("%s: %d joints, %d mesh vertices, %d dumped vertices" % (dump, len(mj), len(mv), len(dv)))
    # bind joints ( model space, from the mesh )
    bindJ = [(quat_std_mat(q[0], q[1], q[2], calc_w(*q)), pos) for _, _, pos, q in mj]
    # the frame
    cands = [("base", anim_world(hier, base, None))] + [(f, anim_world(hier, base, frames[f])) for f in range(len(frames))]

    def jdiff(world):
        d = 0.0
        for j, (R, t) in enumerate(world):
            _, DR, Dt = dj[j]
            d = max(d, max(abs(DR[a][b] - R[a][b]) for a in range(3) for b in range(3)), max(abs(Dt[a] - t[a]) for a in range(3)))
        return d
    diffs = [(jdiff(w), str(f)) for f, w in cands]
    order = sorted(range(len(diffs)), key=lambda k: diffs[k][0])
    best = (diffs[order[0]][0], cands[order[0]][0])
    print("joints: nearest file frame %s ( largest difference %.2e ); next nearest %.2e ( frame %s )" % (best[1], best[0],
          diffs[order[1]][0], diffs[order[1]][1]))
    if want is not None:
        world = cands[want + 1][1] if want >= 0 else cands[0][1]
        print("joints: against file frame %d: largest difference %.2e" % (want, jdiff(world)))
    world = dict(cands)[best[1]]
    # vertices
    srcBind, srcPack, srcExact = [], [], []
    for (s, tt, first, cnt) in mv:
        ws = mw[first:first + cnt]
        b = [0.0, 0.0, 0.0]
        e = [0.0, 0.0, 0.0]
        for jt, w, off in ws:
            R, t = bindJ[jt]
            p = [a + c for a, c in zip(mvec(R, off), t)]
            b = [x + w * y for x, y in zip(b, p)]
            AR, At = world[jt]
            pa = [a + c for a, c in zip(mvec(AR, off), At)]
            e = [x + w * y for x, y in zip(e, pa)]
        srcBind.append(b); srcExact.append(e); srcPack.append(pack([(jt, w) for jt, w, _ in ws]))
    # skin matrices of the file: anim * inverse( bind )
    skin = []
    for j in range(len(mj)):
        BR, Bt = bindJ[j]; AR, At = world[j]
        IR = transpose(BR); It = [-x for x in mvec(IR, Bt)]
        skin.append((mmul(AR, IR), [a + c for a, c in zip(mvec(AR, It), At)]))
    bindMax = packBad = 0; skinMax = exactMax = 0.0; worst = None; extra = 0
    for i, d in enumerate(dv):
        if i < len(mv):
            src = i
        else:
            extra += 1
            src = min(range(len(mv)), key=lambda k: sum((a - c) ** 2 for a, c in zip(srcBind[k], d["bind"])))
        bindMax = max(bindMax, max(abs(a - c) for a, c in zip(srcBind[src], d["bind"])))
        fj, fw = srcPack[src]
        if fj != d["j"] or fw != d["w"]:
            # a zero weight's joint index is not looked at
            if fw != d["w"] or any(fj[k] != d["j"][k] for k in range(4) if fw[k] > 0):
                packBad += 1
        p = [0.0, 0.0, 0.0]
        for k in range(4):
            R, t = skin[d["j"][k]]
            q = [a + c for a, c in zip(mvec(R, d["bind"]), t)]
            p = [x + d["w"][k] / 255.0 * y for x, y in zip(p, q)]
        skinMax = max(skinMax, max(abs(a - c) for a, c in zip(p, d["v"])))
        ed = max(abs(a - c) for a, c in zip(srcExact[src], d["v"]))
        if worst is None or ed > exactMax:
            exactMax = ed; worst = (i, src, mw[mv[src][2]:mv[src][2] + mv[src][3]])
    print("bind: largest difference %.2e over %d vertices ( %d seam copies )" % (bindMax, len(dv), extra))
    print("packing: %d of %d vertices differ from the rule" % (packBad, len(dv)))
    print("skin, packed weights: largest difference %.2e" % skinMax)
    print("skin, every weight exact: largest difference %.4f at dumped vertex %d ( mesh vertex %d, %d weights %s )" % (
        exactMax, worst[0], worst[1], len(worst[2]), " ".join("%d:%.3f" % (a, b) for a, b, _ in worst[2])))


main()
