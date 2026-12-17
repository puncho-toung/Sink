"""stockcheck.py BASE: the rules the new cache readers enforce, applied in Python to every .bmd5mesh, .bmd5anim and static
model cache ( generated/rendermodels ) in the shipped resource packs under BASE ( _*.resources and maps/*.resources ).
A stock file the readers would refuse is printed with its reason: none may be ( they cannot be rebuilt, no source ships )."""
import glob, os, struct, sys

BASE = sys.argv[1]


def toc(path):
    f = open(path, "rb")
    magic, tabOff, tabLen = struct.unpack(">III", f.read(12))
    if magic != 0xD000000D:
        return []
    f.seek(tabOff)
    n = struct.unpack(">I", f.read(4))[0]
    out = []
    for i in range(n):
        l = struct.unpack("<I", f.read(4))[0]
        name = f.read(l).decode("latin1")
        off, ln = struct.unpack(">II", f.read(8))
        out.append((name, off, ln))
    return out


class R:
    def __init__(self, b):
        self.b = b; self.p = 0

    def left(self):
        return len(self.b) - self.p

    def need(self, n, why):
        if self.left() < n:
            raise ValueError("cut short: " + why)

    def i32(self):
        self.need(4, "int"); v = struct.unpack_from(">i", self.b, self.p)[0]; self.p += 4; return v

    def u32(self):
        self.need(4, "int"); v = struct.unpack_from(">I", self.b, self.p)[0]; self.p += 4; return v

    def boolean(self, why):
        self.need(1, why); v = self.b[self.p]; self.p += 1
        if v > 1:
            raise ValueError("flag not 0 or 1: " + why)
        return v

    def skip(self, n, why):
        self.need(n, why); self.p += n

    def string(self, maxlen=1024):
        self.need(4, "string length")
        n = struct.unpack_from("<i", self.b, self.p)[0]; self.p += 4
        if n < 0 or n > maxlen or n > self.left():
            raise ValueError("string length %d" % n)
        s = self.b[self.p:self.p + n]; self.p += n
        return s

    def fits(self, count, size, maxc, why):
        if count < 0 or count > maxc or count * size > self.left():
            raise ValueError(why + " %d" % count)


BRM_BFG, BRM_AUTO, BRM = 0x42524D6C, 0x42524D70, 0x42524D71


def brm(r, md5=True, stats=None):
    """the static part, as idRenderModelStatic::LoadBinaryModel reads it ( v108 BFG, v112 auto chunk, v113 )"""
    magic = r.u32()
    if magic not in (BRM_BFG, BRM_AUTO, BRM):
        raise ValueError("BRM magic %08x" % magic)
    bfg = magic == BRM_BFG
    r.skip(8, "time stamp")
    ns = r.i32(); r.fits(ns, 9, 1 << 16, "surfaces")
    if md5 and ns:
        raise ValueError("surfaces in an md5 model: %d" % ns)
    for s in range(ns):
        r.skip(4, "surface id")
        r.string()
        if not r.boolean("geometry flag"):
            continue
        r.skip(24, "bounds")
        if bfg:
            r.skip(4, "ambientViewCount")
        for _ in range(4 if bfg else 5):
            r.boolean("surface flag")
        nv = r.i32(); inFile = r.i32()
        if nv < 0 or nv > (1 << 24) or (inFile != 0 and inFile != nv):
            raise ValueError("vertex count %d in file %d" % (nv, inFile))
        if inFile > 0:
            r.fits(nv, 32, 1 << 24, "vertices"); r.p += 32 * nv
        if bfg:
            n = r.i32(); r.fits(n, 16, 1 << 24, "shadow vertices"); r.p += 16 * n
        ni = r.i32(); r.fits(ni, 2, 1 << 26, "indexes")
        if ni % 3:
            raise ValueError("index count %d" % ni)
        idx = struct.unpack_from(">%dH" % ni, r.b, r.p) if ni else (); r.p += 2 * ni
        if any(x >= nv for x in idx):
            raise ValueError("index past the vertices")
        sil = r.i32()
        if sil != 0 and sil != ni:
            raise ValueError("silhouette index count %d of %d" % (sil, ni))
        if sil > 0:
            r.fits(ni, 2, 1 << 26, "silhouette indexes")
            idx = struct.unpack_from(">%dH" % ni, r.b, r.p); r.p += 2 * ni
            if any(x >= nv for x in idx):
                raise ValueError("silhouette index past the vertices")
        nm = r.i32(); r.fits(nm, 4, nv, "mirrored vertices")
        mir = struct.unpack_from(">%di" % nm, r.b, r.p) if nm else (); r.p += 4 * nm
        if any(x < 0 or x >= nv for x in mir):
            raise ValueError("mirrored vertex")
        nd = r.i32(); r.fits(nd, 8, nv, "duplicated vertices")
        dup = struct.unpack_from(">%di" % (2 * nd), r.b, r.p) if nd else (); r.p += 8 * nd
        if any(x < 0 or x >= nv for x in dup):
            raise ValueError("duplicated vertex")
        if bfg:
            n = r.i32(); r.fits(n, 8, 1 << 26, "silhouette edges"); r.p += 8 * n
        if r.boolean("dominant tris flag"):
            r.fits(nv, 16, 1 << 24, "dominant tris")
            for v in range(nv):
                v2, v3 = struct.unpack_from(">HH", r.b, r.p + 16 * v)
                if v2 >= nv or v3 >= nv:
                    raise ValueError("dominant triangle past the vertices")
            r.p += 16 * nv
        if bfg:
            r.skip(12, "stub")
        else:
            n = r.i32(); r.fits(n, 16, 1 << 24, "occluder vertices"); r.p += 16 * n
            m = r.i32(); r.fits(m, 4, 1 << 26, "occluder indexes")
            idx = struct.unpack_from(">%dI" % m, r.b, r.p) if m else (); r.p += 4 * m
            if any(x >= n for x in idx):
                raise ValueError("occluder index past its vertices")
    r.skip(24 + 12, "tail")
    r.string()
    flags = [r.boolean("model flag") for _ in range(9)]
    if stats is not None:
        for i, name in enumerate(("isStaticWorldModel", "defaulted", "purged", "fastLoad", "reloadable", "levelLoadReferenced",
                                  "hasDrawingSurfaces", "hasInteractingSurfaces", "hasShadowCastingSurfaces")):
            stats[name] = stats.get(name, 0) + flags[i]
        stats["files"] = stats.get("files", 0) + 1
        stats["magic %08x" % magic] = stats.get("magic %08x" % magic, 0) + 1
    if magic == BRM:
        r.skip(4, "materials hash")


def md5b(r):
    if r.u32() != 0x35444D6A:
        raise ValueError("MD5B magic")
    nj = r.i32(); r.fits(nj, 8, 256, "joints")
    for i in range(nj):
        r.string()
        p = r.i32()
        if (p != -1) if i == 0 else (p < 0 or p >= i):
            raise ValueError("joint %d parent %d" % (i, p))
    n = r.i32()
    if n != nj:
        raise ValueError("default pose count")
    r.skip(28 * n, "default pose")
    n = r.i32()
    if n != ((nj + 1) & ~1):
        raise ValueError("inverted pose count %d for %d joints" % (n, nj))
    r.skip(48 * n, "inverted pose")
    nm = r.i32(); r.fits(nm, 48, 1 << 12, "meshes")
    for m in range(nm):
        r.string()
        nv, nt, nmj = r.i32(), r.i32(), r.i32()
        r.fits(nmj, 1, nj, "mesh joints")
        mj = r.b[r.p:r.p + nmj]; r.p += nmj
        if any(x >= nj for x in mj):
            raise ValueError("mesh joint")
        r.skip(4, "maxJointVertDist")
        src, out, ni, nmir, nd, nse = [r.i32() for _ in range(6)]
        if src < 0 or src != nv or nmir < 0 or out != src + nmir or out > 65536 or ni < 0 or ni != nt * 3 or nd < 0 or nd > out or nse < 0:
            raise ValueError("mesh counts src %d nv %d out %d mir %d idx %d tris %d dup %d sil %d" % (src, nv, out, nmir, ni, nt, nd, nse))
        r.need(out * 32 + ni * 4 + nmir * 4 + nd * 8 + nse * 8 + 4, "mesh data")
        for v in range(out):
            o = r.p + v * 32
            col = r.b[o + 24:o + 28]; w = r.b[o + 28:o + 32]
            if any(c >= nj for c in col) or sum(w) != 255:
                raise ValueError("vertex %d joints %s weights %s" % (v, list(col), list(w)))
        r.p += out * 32
        idx = struct.unpack_from(">%dH" % (2 * ni), r.b, r.p) if ni else (); r.p += 4 * ni
        if any(x >= out for x in idx):
            raise ValueError("index past the vertices")
        mir = struct.unpack_from(">%di" % nmir, r.b, r.p) if nmir else (); r.p += 4 * nmir
        if any(x < 0 or x >= src for x in mir):
            raise ValueError("mirrored vertex")
        dup = struct.unpack_from(">%di" % (2 * nd), r.b, r.p) if nd else (); r.p += 8 * nd
        if any(x < 0 or x >= out for x in dup):
            raise ValueError("duplicated vertex")
        r.p += 8 * nse
        r.skip(4, "surfaceNum")
    if r.left():
        raise ValueError("%d bytes after the model" % r.left())


def anim(r):
    if r.u32() != 0x424D4465:
        raise ValueError("anim magic")
    r.skip(8, "time stamp")
    nf, fr, ln, nj, nac = [r.i32() for _ in range(5)]
    if nf <= 0 or fr <= 0 or nj <= 0 or nj > 256 or nac < 0 or nac > nj * 6 or ln != ((nf - 1) * 1000 + fr - 1) // fr:
        raise ValueError("header frames %d rate %d length %d joints %d components %d" % (nf, fr, ln, nj, nac))
    nb = r.i32()
    if nb != nf:
        raise ValueError("bounds count %d for %d frames" % (nb, nf))
    r.skip(24 * nb, "bounds")
    n = r.i32()
    if n != nj:
        raise ValueError("joint info count")
    for i in range(n):
        name = r.string()
        if not name:
            raise ValueError("empty joint name")
        p, bits, fc = r.i32(), r.i32(), r.i32()
        if ((p != -1) if i == 0 else (p < 0 or p >= i)) or bits < 0 or bits > 63 or fc < 0 or fc + bin(bits).count("1") > nac:
            raise ValueError("joint %d parent %d bits %d first %d of %d" % (i, p, bits, fc, nac))
    n = r.i32()
    if n != nj:
        raise ValueError("base frame count")
    r.skip(28 * n, "base frame")
    n = r.i32()
    if n != nf * nac:
        raise ValueError("component count %d for %d x %d" % (n, nf, nac))
    r.skip(4 * (n + 1), "components")
    r.skip(12, "total delta")
    if r.left():
        raise ValueError("%d bytes after the anim" % r.left())


counts = {"mesh": [0, 0], "anim": [0, 0], "static": [0, 0]}
stats = {"mesh": {}, "static": {}}
packs = sorted(glob.glob(os.path.join(BASE, "*.resources")) + glob.glob(os.path.join(BASE, "maps", "*.resources")))
for pk in packs:
    data = open(pk, "rb")
    for name, off, ln in toc(pk):
        low = name.lower()
        if low.endswith(".bmd5mesh"):
            kind = "mesh"
        elif low.endswith(".bmd5anim"):
            kind = "anim"
        elif low.startswith("generated/rendermodels/"):
            kind = "static"
        else:
            continue
        data.seek(off)
        b = data.read(ln)
        counts[kind][0] += 1
        try:
            r = R(b)
            if kind == "mesh":
                brm(r, True, stats["mesh"]); md5b(r)
            elif kind == "static":
                brm(r, False, stats["static"])
            else:
                anim(r)
        except Exception as e:
            counts[kind][1] += 1
            print("REFUSED %s %s: %s" % (os.path.basename(pk), name, e))
print("packs %d; md5 meshes %d ( refused %d ), anims %d ( refused %d ), static models %d ( refused %d )" % (len(packs), counts["mesh"][0], counts["mesh"][1], counts["anim"][0], counts["anim"][1], counts["static"][0], counts["static"][1]))
for k in ("mesh", "static"):
    print(k, "flags set ( files with the flag 1 ):", ", ".join("%s %d" % (n, v) for n, v in sorted(stats[k].items())))
