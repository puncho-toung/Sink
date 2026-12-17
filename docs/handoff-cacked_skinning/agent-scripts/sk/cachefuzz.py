"""cachefuzz.py WHO EXE [--prime] [--gen] [--run] [--modes dev,pack] [--only TAG] [--sample N] : damaged model and anim cache
files through the test commands modelCacheVerify ( renderer/ModelManager.cpp ), animCacheVerify ( d3xp/anim/Anim_Testmodel.cpp )
and cacheFuzzRun ( renderer/ModelManager.cpp ), which a build needs ( phase7\\sk\\merge\\tests.diff ).

WHO is the rig's agent name ( sk, main, ... ): fixtures and corpus go into testrig\\save-WHO\\base, the good caches are the ones
the game wrote into testrig\\base-WHO\\base\\generated, or for the stock ones the files in the shipped .resources; logs go into
phase7\\logs. Steps, all by default:
  --prime  copies the fixtures ( phase7\\sk\\merge\\fixtures ) into save-WHO\\base when they are not there, and runs the game
           once on p2a so that it writes the good caches of every fixture ( models and anims, md5 and glTF )
  --gen    walks each good cache by its format ( the writers: idRenderModelStatic::WriteBinaryModel in its three versions,
           idRenderModelMD5::, idRenderModelGLTF::, idMD5Anim::WriteBinary, and the trailer of framework/File.h ) and writes
           the cases into save-WHO\\base\\sk_cachefuzz: the file cut at every structural boundary and inside every long array,
           every count set to 0, 1, -1, the largest int and one past its real value, and 300 seeded random bit and word changes
           a file ( seed 7 ). A cache the game wrote ( it carries a trailer ) gives three sets:
             TAG   the damaged file itself, run as "dev" ( its source is there: a refusal is rebuilt from it ) and as "pack"
                   ( no source: a refusal leaves the default model );
             TAGb  the same cases on the file without its trailer, run as "pack": what only the readers' checks stand against,
                   as for the stock packs' files, which carry no trailer;
             TAGt  the same cases with a good trailer made again over the damaged bytes, run as "dev": a writer's fault or a
                   CRC collision, a refusal by the reader followed by the rebuild on the same object.
           A stock cache ( "pack:" below ) gives one set, run as "pack".
  --run    runs every case and sorts it by what the game printed:
             refused / refused, rebuilt equal / loaded, equal          good
             loaded, DIFFERS                                          a model or anim other than the good one, used without a crash
             refused, rebuilt DIFFERS                                 the refused read spoiled the rebuild
             no answer before the game ended = CRASH; the game stopped at the time limit = HANG
           One game start runs the cases from a jobs file through cacheFuzzRun, which prints case_<key> before each; when a
           game ends early the case it ended in is marked and the next start begins after it.
An AddressSanitizer exe: set COE_PREFIX ( one report file a game start: COE_PREFIX + NN.txt ), as phase7\\main\\t_fuzz.py, and
ASAN_OPTIONS=continue_on_error=1 as phase7\\main\\t_asan.sh. FUZZ_TIMEOUT ( default 900 s ) is the time limit of one game start.
Results: phase7\\sk\\cachefuzz-WHO.txt, one line a case."""
import glob, os, random, re, shutil, struct, subprocess, sys, zlib

PY = sys.executable
P7 = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
FIXTURES = os.path.join(P7, "sk", "merge", "fixtures")

args = sys.argv[1:]
if len(args) < 2:
    sys.exit(__doc__)
WHO, EXE = args[0], os.path.abspath(args[1])
steps = [a for a in args[2:] if a in ("--prime", "--gen", "--run")] or ["--prime", "--gen", "--run"]
MODES = ["dev", "pack"]
if "--modes" in args:
    MODES = args[args.index("--modes") + 1].split(",")
ONLY = args[args.index("--only") + 1] if "--only" in args else None
SAMPLE = int(args[args.index("--sample") + 1]) if "--sample" in args else 0
SAVE = os.path.join(RIG, "save-" + WHO, "base")
BASE = os.path.join(RIG, "base-" + WHO, "base")
CORPUS = os.path.join(SAVE, "sk_cachefuzz")

# the good files: tag, kind, generated file ( a glob under BASE or SAVE, or pack: a name in BASE's .resources ), source,
# extra argument ( import options of a model, the model def of a glTF anim )
GOOD = [
    ("c4m", "model", "generated/rendermodels/models/sk/sk_chain4.bmd5mesh", "models/sk/sk_chain4.md5mesh", ""),
    ("w6m", "model", "generated/rendermodels/models/sk/sk_w6.bmd5mesh", "models/sk/sk_w6.md5mesh", ""),
    ("j1m", "model", "generated/rendermodels/models/sk/sk_j1.bmd5mesh", "models/sk/sk_j1.md5mesh", ""),
    ("gam", "model", "generated/rendermodels/models/sk/sk_gltf_a.????????????????.bglb", "models/sk/sk_gltf_a.glb", "-addorigin"),
    ("gbm", "model", "generated/rendermodels/models/sk/sk_gltf_b.????????????????.bglb", "models/sk/sk_gltf_b.glb", "-addorigin"),
    ("c4a", "anim", "generated/anim/models/sk/sk_chain4_bend.bMD5anim", "models/sk/sk_chain4_bend.md5anim", ""),
    ("w6a", "anim", "generated/anim/models/sk/sk_w6_bend.bMD5anim", "models/sk/sk_w6_bend.md5anim", ""),
    ("gaa", "anim", "generated/anim/models/sk/sk_gltf_a.nm_Anim_0.????????????????.g2.bMD5anim", "models/sk/sk_gltf_a.Anim_0.glb", "sk_gltf_a"),
    # stock caches of 2012 ( BRM version 108 ), read from _common.resources: no source ships, so "pack" only
    ("lwp", "model", "pack:generated/rendermodels/models/items/powercell/powercell1_lo.blwo", "models/items/powercell/powercell1_lo.lwo", ""),
    ("fsm", "model", "pack:generated/rendermodels/models/md5/weapons/fists_view/fists.bmd5mesh", "models/md5/weapons/fists_view/fists.md5mesh", ""),
    ("fsa", "anim", "pack:generated/anim/models/md5/weapons/fists_view/raise.bmd5anim", "models/md5/weapons/fists_view/raise.md5anim", ""),
]


def pack_toc(path):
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


def find_good(pattern):
    """( bytes, the name the game opens it by ), or ( None, None )"""
    if pattern.startswith("pack:"):
        want = pattern[5:].lower()
        for pk in sorted(glob.glob(os.path.join(BASE, "*.resources"))):
            for name, off, ln in pack_toc(pk):
                if name.lower() == want:
                    f = open(pk, "rb"); f.seek(off)
                    return f.read(ln), name
        return None, None
    for root in (BASE, SAVE):
        hits = sorted(glob.glob(os.path.join(root, pattern.replace("/", os.sep))))
        if hits:
            return open(hits[-1], "rb").read(), os.path.relpath(hits[-1], root).replace(os.sep, "/")
    return None, None


# ---------------------------------------------------------------- format walks: ( offset, size, kind, name ) a field
class Walk:
    def __init__(self, b):
        self.b = b; self.p = 0; self.f = []

    def field(self, size, kind, name):
        if self.p + size > len(self.b):
            raise ValueError("past the end at %s" % name)
        self.f.append((self.p, size, kind, name)); self.p += size

    def i32(self, kind, name):
        v = struct.unpack_from(">i", self.b, self.p)[0]; self.field(4, kind, name); return v

    def u32(self, kind, name):
        v = struct.unpack_from(">I", self.b, self.p)[0]; self.field(4, kind, name); return v

    def str_(self, name):
        n = struct.unpack_from("<i", self.b, self.p)[0]
        self.field(4, "strlen", name + ".len")
        if n > 0:
            self.field(n, "bytes", name)
        return n

    def boolean(self, name):
        v = self.b[self.p]; self.field(1, "bool", name); return v

    def array(self, count, size, name):
        if count > 0 and size > 0:
            self.field(count * size, "array", name)


BRM_BFG, BRM_AUTO, BRM = 0x42524D6C, 0x42524D70, 0x42524D71


def walk_brm(w):
    magic = w.u32("magic", "brm.magic")
    bfg = magic == BRM_BFG
    w.field(8, "i64", "brm.timeStamp")
    ns = w.i32("count", "brm.numSurfaces")
    for s in range(ns):
        w.i32("int", "surf%d.id" % s)
        w.str_("surf%d.material" % s)
        if w.boolean("surf%d.isGeometry" % s):
            w.field(24, "floats", "tri%d.bounds" % s)
            if bfg:
                w.i32("int", "tri%d.ambientViewCount" % s)
            for n in ("generateNormals", "tangentsCalculated", "perfectHull", "referencedIndexes") + (() if bfg else ("isAutoChunked",)):
                w.boolean("tri%d.%s" % (s, n))
            nv = w.i32("count", "tri%d.numVerts" % s)
            inFile = w.i32("count", "tri%d.vertsInFile" % s)
            if inFile > 0:
                w.array(nv, 32, "tri%d.verts" % s)
            if bfg:
                w.array(w.i32("count", "tri%d.numShadowVerts" % s), 16, "tri%d.shadowVerts" % s)
            ni = w.i32("count", "tri%d.numIndexes" % s)
            w.array(ni, 2, "tri%d.indexes" % s)
            sil = w.i32("count", "tri%d.silInFile" % s)
            if sil > 0:
                w.array(ni, 2, "tri%d.silIndexes" % s)
            w.array(w.i32("count", "tri%d.numMirroredVerts" % s), 4, "tri%d.mirroredVerts" % s)
            w.array(w.i32("count", "tri%d.numDupVerts" % s), 8, "tri%d.dupVerts" % s)
            if bfg:
                w.array(w.i32("count", "tri%d.numSilEdges" % s), 8, "tri%d.silEdges" % s)
            if w.boolean("tri%d.hasDominantTris" % s):
                w.array(nv, 16, "tri%d.dominantTris" % s)
            if bfg:
                w.field(12, "ints", "tri%d.stub" % s)
            else:
                w.array(w.i32("count", "tri%d.numMocVerts" % s), 16, "tri%d.mocVerts" % s)
                w.array(w.i32("count", "tri%d.numMocIndexes" % s), 4, "tri%d.mocIndexes" % s)
    w.field(24, "floats", "brm.bounds")
    for n in ("overlaysAdded", "lastModifiedFrame", "lastArchivedFrame"):
        w.i32("int", "brm." + n)
    w.str_("brm.name")
    for n in ("isStaticWorldModel", "defaulted", "purged", "fastLoad", "reloadable", "levelLoadReferenced",
              "hasDrawingSurfaces", "hasInteractingSurfaces", "hasShadowCastingSurfaces"):
        w.boolean("brm." + n)
    if magic == BRM:
        w.u32("int", "brm.materialsHash")


def walk_joints(w, tag):
    nj = w.i32("count", tag + ".numJoints")
    for j in range(nj):
        w.str_("%s.joint%d.name" % (tag, j))
        w.i32("index", "%s.joint%d.parent" % (tag, j))
    w.array(w.i32("count", tag + ".numDefaultPose"), 28, tag + ".defaultPose")
    w.array(w.i32("count", tag + ".numInverted"), 48, tag + ".invertedDefaultPose")


def walk_md5b(w):
    w.u32("magic", "md5b.magic")
    walk_joints(w, "md5b")
    nm = w.i32("count", "md5b.numMeshes")
    for m in range(nm):
        t = "mesh%d" % m
        w.str_(t + ".material")
        w.i32("count", t + ".numVerts")
        w.i32("count", t + ".numTris")
        w.array(w.i32("count", t + ".numMeshJoints"), 1, t + ".meshJoints")
        w.field(4, "float", t + ".maxJointVertDist")
        w.i32("count", t + ".numSourceVerts")
        nov = w.i32("count", t + ".numOutputVerts")
        ni = w.i32("count", t + ".numIndexes")
        nmv = w.i32("count", t + ".numMirroredVerts")
        nd = w.i32("count", t + ".numDupVerts")
        nse = w.i32("count", t + ".numSilEdges")
        w.array(nov, 32, t + ".verts")
        if ni > 0:
            w.array(ni, 2, t + ".indexes")
            w.array(ni, 2, t + ".silIndexes")
        w.array(nmv, 4, t + ".mirroredVerts")
        w.array(nd, 8, t + ".dupVerts")
        w.array(nse, 8, t + ".silEdges")
        w.i32("index", t + ".surfaceNum")


def walk_glmb(w):
    w.u32("magic", "glmb.magic")
    w.field(8, "i64", "glmb.declTimeStamp")
    for n in ("declModelDefName", "commandLine"):
        w.str_("glmb." + n)
    w.i32("int", "glmb.model_state")
    w.i32("int", "glmb.rootID")
    w.boolean("glmb.hasAnimations")
    w.field(4, "float", "glmb.maxJointVertDist")
    for n in ("gltfFileName", "rootName", "resolvedGltfSource"):
        w.str_("glmb." + n)
    walk_joints(w, "glmb")


def walk_anim(w):
    w.u32("magic", "anim.magic")
    w.field(8, "i64", "anim.timeStamp")
    for n in ("numFrames", "frameRate", "animLength", "numJoints", "numAnimatedComponents"):
        w.i32("count", "anim." + n)
    w.array(w.i32("count", "anim.numBounds"), 24, "anim.bounds")
    nj = w.i32("count", "anim.numJointInfo")
    for j in range(nj):
        w.str_("anim.joint%d.name" % j)
        w.i32("index", "anim.joint%d.parentNum" % j)
        w.i32("int", "anim.joint%d.animBits" % j)
        w.i32("index", "anim.joint%d.firstComponent" % j)
    w.array(w.i32("count", "anim.numBaseFrame"), 28, "anim.baseFrame")
    nc = w.i32("count", "anim.numComponents")
    w.array(nc + 1, 4, "anim.componentFrames")
    w.field(12, "floats", "anim.totalDelta")


TRAILER_MAGIC = 0x47435243   # 'GCRC', framework/File.h


def has_trailer(b):
    return len(b) >= 12 and struct.unpack_from(">I", b, len(b) - 12)[0] == TRAILER_MAGIC


def with_trailer(payload):
    """the trailer CacheFile_Write appends: the magic, the CRC-32 of the payload ( CRC32_BlockChecksum, the zlib CRC ) and its
    length, each big-endian"""
    return payload + struct.pack(">III", TRAILER_MAGIC, zlib.crc32(payload) & 0xffffffff, len(payload))


def walk(kind, path, b):
    if has_trailer(b):
        fields = walk(kind, path, b[:-12])
        n = len(b) - 12
        return fields + [(n, 4, "magic", "trailer.magic"), (n + 4, 4, "int", "trailer.crc"), (n + 8, 4, "count", "trailer.length")]
    w = Walk(b)
    low = path.lower()
    if kind == "anim":
        walk_anim(w)
    else:
        walk_brm(w)
        if low.endswith(".bmd5mesh"):
            walk_md5b(w)
        elif low.endswith(".bglb"):
            walk_glmb(w)
    if w.p != len(b):
        raise ValueError("%s: the walk ends at %d of %d bytes" % (path, w.p, len(b)))
    return w.f


# ---------------------------------------------------------------- the cases
def cases_for(tag, kind, path, b):
    fields = walk(kind, path, b)
    out = []
    # cut at every structural boundary: before every field, and inside the long arrays at their middle
    cuts = set([0, 1, 2, 3, len(b) - 1])
    for off, size, k, name in fields:
        cuts.add(off)
        if k in ("array", "bytes") and size > 8:
            cuts.add(off + size // 2)
    for c in sorted(x for x in cuts if 0 <= x < len(b)):
        out.append(("cut%d" % c, b[:c]))
    # every count to 0, 1, -1, the largest int, and one past its real value
    for off, size, k, name in fields:
        if k not in ("count", "strlen", "index"):
            continue
        fmt = "<i" if k == "strlen" else ">i"
        real = struct.unpack_from(fmt, b, off)[0]
        for label, v in (("zero", 0), ("one", 1), ("neg", -1), ("max", 0x7fffffff), ("past", real + 1)):
            if v == real:
                continue
            nb = bytearray(b); struct.pack_into(fmt, nb, off, v)
            out.append(("%s_%d_%s" % (re.sub(r"\W", "", name)[:24], off, label), bytes(nb)))
    # random bit and word changes, seeded per file
    rnd = random.Random("%s:7" % tag)
    for i in range(300):
        nb = bytearray(b)
        for _ in range(rnd.choice((1, 1, 2, 8))):
            o = rnd.randrange(0, len(nb))
            if rnd.random() < 0.5 or o + 4 > len(nb):
                nb[o] ^= 1 << rnd.randrange(8)
            else:
                nb[o:o + 4] = struct.pack(">I", rnd.choice((0xffffffff, 0x7fffffff, 0x80000000, 0, 1, 0x7fc00000, 0x7f800000, rnd.getrandbits(32))))
        out.append(("r%d" % i, bytes(nb)))
    return out


def gen():
    if os.path.isdir(CORPUS):
        shutil.rmtree(CORPUS)
    os.makedirs(CORPUS)
    rows = []
    for tag, kind, pattern, source, extra in GOOD:
        if ONLY and tag != ONLY:
            continue
        b, rel = find_good(pattern)
        if b is None:
            print("no good file for", tag, pattern); continue
        if pattern.startswith("pack:"):
            variants = [(tag, b, "pack", False)]
        elif has_trailer(b):
            payload = b[:-12]
            variants = [(tag, b, "dev,pack", False), (tag + "b", payload, "pack", False), (tag + "t", payload, "dev", True)]
        else:
            print("%s: %s has no trailer: prime the caches with a build that writes it" % (tag, rel)); continue
        for vtag, vb, modes, retrail in variants:
            cs = cases_for(vtag, kind, rel, vb)
            for name, data in cs:
                cid = "%s_%s" % (vtag, name)
                open(os.path.join(CORPUS, cid + ".bin"), "wb").write(with_trailer(data) if retrail else data)
                rows.append((cid, kind, rel, source, extra, modes))
            print(vtag, rel, len(vb), "bytes,", len(walk(kind, rel, vb)), "fields,", len(cs), "cases,", modes)
    with open(os.path.join(CORPUS, "cases.txt"), "w", newline="\n") as f:
        f.write("".join("%s\t%s\t%s\t%s\t%s\t%s\n" % r for r in rows))
    print(len(rows), "cases in", CORPUS)


def prime():
    if not os.path.isfile(os.path.join(SAVE, "def", "sk_gltf.def")):
        for root, dirs, files in os.walk(FIXTURES):
            for f in files:
                src = os.path.join(root, f)
                dst = os.path.join(SAVE, os.path.relpath(src, FIXTURES))
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if not os.path.exists(dst):
                    shutil.copy2(src, dst)
    lines = ["wait 30"]
    for model, anims in (("sk_chain4", ("bend",)), ("sk_w6", ("bend",)), ("sk_j1", ("idle",)), ("sk_gltf_a", ("idle",)), ("sk_gltf_b", ("idle",))):
        lines += ["testModel " + model] + ["testAnim " + a for a in anims] + ["wait 5"]
    lines += ["echo == primed", "quit"]
    open(os.path.join(SAVE, "sk_cf_prime.cfg"), "w", newline="\n").write("\n".join(lines) + "\n")
    r = subprocess.run([PY, os.path.join(P7, "tools", "rigrun.py"), WHO, "cfprime", "p2a", "sk_cf_prime.cfg", "--timeout", "300", "--exe", EXE], capture_output=True, text=True)
    print(r.stdout.strip()[-200:])


def run():
    rows = [l.split("\t") for l in open(os.path.join(CORPUS, "cases.txt")).read().splitlines() if l.strip()]
    if ONLY:
        rows = [r for r in rows if r[0].split("_")[0] in (ONLY, ONLY + "b", ONLY + "t")]
    if SAMPLE:
        # every n-th case of each set, so that cuts, counts and random changes all appear
        byTag = {}
        for r in rows:
            byTag.setdefault(r[0].split("_")[0], []).append(r)
        rows = []
        for tag, rs in byTag.items():
            step = max(1, len(rs) // SAMPLE)
            rows += rs[::step][:SAMPLE]
    jobs = []
    for cid, kind, good, source, extra, modes in rows:
        for m in modes.split(","):
            if m in MODES:
                jobs.append(("%s_%s" % (cid, m), kind, "sk_cachefuzz/%s.bin" % cid, good, source, extra or "-", m))
    with open(os.path.join(CORPUS, "jobs.txt"), "w", newline="\n") as f:
        f.write("".join("\t".join(j) + "\n" for j in jobs))
    index = {j[0]: i for i, j in enumerate(jobs)}
    res = {}
    first = 0
    starts = 0
    while first < len(jobs) and starts < 400:
        starts += 1
        with open(os.path.join(SAVE, "sk_cf_run.cfg"), "w", newline="\n") as f:
            f.write("wait 10\ncacheFuzzRun sk_cachefuzz/jobs.txt %d\nwait 5\nquit\n" % first)
        env = dict(os.environ)
        if "COE_PREFIX" in env:
            env["COE_LOG_FILE"] = env["COE_PREFIX"] + "%02d.txt" % starts
        r = subprocess.run([PY, os.path.join(P7, "tools", "rigrun.py"), WHO, "cachefuzz", "p2a", "sk_cf_run.cfg", "--timeout",
                            env.get("FUZZ_TIMEOUT", "900"), "--exe", EXE], capture_output=True, text=True, env=env)
        logpath = os.path.join(P7, "logs", "run-%s-cachefuzz.log" % WHO)
        txt = open(logpath, encoding="latin1").read() if os.path.exists(logpath) else ""
        killed = "timeout" in r.stdout.lower()
        parts = re.split(r"(?m)^case_(\w+) *\r?$", txt)
        started = parts[1::2]
        body = dict(zip(parts[1::2], parts[2::2]))
        done = "end" in body
        for key in started:
            if key == "end" or key not in index:
                continue
            m = re.findall(r"(?:model|anim)CacheVerify: %s: ([^\r\n]+)" % re.escape(key), body[key])
            verdicts = [v for v in m if v != "used"]
            if verdicts:
                res[key] = (verdicts[0], "used" in m or not verdicts[0].startswith("loaded"))
            elif key == [k for k in started if k != "end"][-1] and not done:
                res[key] = ("HANG" if killed else "CRASH", r.stdout.strip()[-160:])
            else:
                last = [l for l in body[key].replace("\r", "").split("\n") if l.strip()][-1:]
                res[key] = ("NO ANSWER", last[0][:160] if last else "")
        last = max([index[k] for k in started if k in index], default=first - 1)
        print("start %d: cases %d to %d%s" % (starts, first, last, "" if done else " ( the game ended in case %s: %s )" % (jobs[last][0] if last >= 0 else "-", r.stdout.strip()[-120:])), flush=True)
        if done:
            break
        if last < first:
            print("no case started: the build has no cacheFuzzRun, or the game did not start ( see %s )" % logpath); break
        first = last + 1
    # the summary
    groups = {}
    for key, (v, extra) in res.items():
        mode = key.rsplit("_", 1)[1]
        cls = "CRASH" if v == "CRASH" else "HANG" if v == "HANG" else "NO ANSWER" if v == "NO ANSWER" else re.sub(r" at byte.*", "", v)
        if cls.startswith("loaded") and not extra:
            cls += " ( and then crashed when used )"
        groups.setdefault((mode, key.split("_")[0], cls), []).append(key)
    print("jobs %d, answered %d, game starts %d" % (len(jobs), len(res), starts))
    for (mode, tag, cls), keys in sorted(groups.items()):
        print("%-5s %-5s %-45s %6d   e.g. %s" % (mode, tag, cls, len(keys), " ".join(sorted(keys)[:3])))
    bad = sorted(k for k, (v, e) in res.items() if v in ("CRASH", "HANG", "NO ANSWER") or "rebuilt DIFFERS" in v or (v.startswith("loaded") and not e))
    differs = sorted(k for k, (v, e) in res.items() if v.startswith("loaded, DIFFERS"))
    missing = [j[0] for j in jobs if j[0] not in res]
    out = os.path.join(P7, "sk", "cachefuzz-%s%s.txt" % (WHO, "-sample" if SAMPLE else ""))
    with open(out, "w", newline="\n") as f:
        f.write("".join("%s\t%s\t%s\n" % (k, res[k][0], res[k][1] if not isinstance(res[k][1], bool) else "") for k in sorted(res)))
    print("crash, hang, no answer, a spoiled rebuild or a crash in use: %d; loaded, DIFFERS: %d; not run: %d ( every case: %s )" % (len(bad), len(differs), len(missing), out))


if "--prime" in steps:
    prime()
if "--gen" in steps:
    gen()
if "--run" in steps:
    run()
