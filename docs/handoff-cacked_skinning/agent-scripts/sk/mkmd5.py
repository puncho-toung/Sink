"""mkmd5.py: writes the sk test models (md5mesh / md5anim text) and their defs into testrig/save-sk/base.

Every model is a tube along +z: a chain of joints, one ring of 8 vertices at each joint. Each vertex is weighted to its
ring's joint and its neighbours. The anims bend each joint about x by a sine wave; joint 0 ("origin") stays.

Safe fixtures go into def/sk_test.def. Fixtures made to break the engine (a frame rate of 0, an anim with more joints than
its model, weights outside the list) go into def/sk_hazard.def, model names "sk_hazard_*": they are only parsed when a test
names them. Run with the rig's python; it prints what it wrote."""
import math, os, sys

SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"
OUT = os.path.join(SAVE, "models", "sk")
MATERIAL = "textures/base_wall/lfwall13f3"
SEG = 8.0          # units between joints
RADIUS = 4.0
RING = 8


def joint_names(n):
    return ["origin"] + ["j%03d" % i for i in range(1, n)]


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", newline="\n") as f:
        f.write(text)
    print("wrote", path, len(text), "bytes")


def mesh(name, numJoints, weightsPerVert=3, badWeights=False):
    """a chain of numJoints joints along +z; rings at joints 1..n-1 (at joint 0 too for a 1-joint model)"""
    names = joint_names(numJoints)
    L = []
    L.append("MD5Version 10\ncommandline \"sk test model %s\"\n\nnumJoints %d\nnumMeshes 1\n\njoints {\n" % (name, numJoints))
    for i in range(numJoints):
        z = 0.0 if i == 0 else SEG * i
        L.append("\t\"%s\"\t%d ( 0 0 %.6f ) ( 0 0 0 )\n" % (names[i], i - 1, z))
    L.append("}\n\n")
    rings = list(range(1, numJoints)) if numJoints > 1 else [0]
    verts, tris, weights = [], [], []
    for r, j in enumerate(rings):
        for k in range(RING):
            a = 2.0 * math.pi * k / RING
            pos = (RADIUS * math.cos(a), RADIUS * math.sin(a), SEG * j)
            # the joints and their shares: this ring's joint first
            if weightsPerVert == 3:
                cand = [(j, 0.5), (j - 1, 0.25), (j + 1, 0.25)]
            elif weightsPerVert == 6:
                cand = [(j, 0.30), (j - 1, 0.25), (j + 1, 0.15), (j - 2, 0.12), (j + 2, 0.10), (j + 3, 0.08)]
            else:
                cand = [(j, 1.0)]
            cand = [(jj, w) for jj, w in cand if 0 <= jj < numJoints]
            tot = sum(w for _, w in cand)
            first = len(weights)
            for jj, w in cand:
                jz = 0.0 if jj == 0 else SEG * jj
                weights.append((jj, w / tot, (pos[0], pos[1], pos[2] - jz)))
            verts.append(((k / RING, r / max(1, len(rings) - 1)), first, len(cand)))
    for r in range(len(rings) - 1):
        for k in range(RING):
            a = r * RING + k
            b = r * RING + (k + 1) % RING
            c = (r + 1) * RING + k
            d = (r + 1) * RING + (k + 1) % RING
            tris.append((a, c, b))
            tris.append((b, c, d))
    if len(rings) == 1:
        for k in range(1, RING - 1):
            tris.append((0, k, k + 1))
    L.append("mesh {\n\tshader \"%s\"\n\n\tnumverts %d\n" % (MATERIAL, len(verts)))
    for i, (st, first, cnt) in enumerate(verts):
        L.append("\tvert %d ( %.6f %.6f ) %d %d\n" % (i, st[0], st[1], first, cnt))
    L.append("\n\tnumtris %d\n" % len(tris))
    for i, t in enumerate(tris):
        L.append("\ttri %d %d %d %d\n" % (i, t[0], t[1], t[2]))
    numw = len(weights) - (len(weights) // 2 if badWeights else 0)
    L.append("\n\tnumweights %d\n" % numw)
    for i, (jj, w, off) in enumerate(weights[:numw]):
        L.append("\tweight %d %d %.6f ( %.6f %.6f %.6f )\n" % (i, jj, w, off[0], off[1], off[2]))
    L.append("}\n")
    write(os.path.join(OUT, name + ".md5mesh"), "".join(L))


def anim(name, numJoints, numFrames, frameRate, amp=0.5, phase=0.3, speed=1.0):
    """joint 0 still; joints 1.. turn about x by amp*sin(...): one animated component (qx) each"""
    names = joint_names(numJoints)
    comps = numJoints - 1
    L = []
    L.append("MD5Version 10\ncommandline \"sk test anim %s\"\n\nnumFrames %d\nnumJoints %d\nframeRate %d\nnumAnimatedComponents %d\n\nhierarchy {\n"
             % (name, numFrames, numJoints, frameRate, comps))
    for i in range(numJoints):
        if i == 0:
            L.append("\t\"%s\"\t-1 0 0\n" % names[i])
        else:
            L.append("\t\"%s\"\t%d 8 %d\n" % (names[i], i - 1, i - 1))
    L.append("}\n\nbounds {\n")
    h = SEG * (numJoints - 1)
    for f in range(numFrames):
        L.append("\t( %.6f %.6f %.6f ) ( %.6f %.6f %.6f )\n" % (-h - RADIUS, -h - RADIUS, -h - RADIUS, h + RADIUS, h + RADIUS, h + RADIUS))
    L.append("}\n\nbaseframe {\n")
    for i in range(numJoints):
        z = 0.0 if i == 0 else SEG
        L.append("\t( 0 0 %.6f ) ( 0 0 0 )\n" % z)
    L.append("}\n\n")
    for f in range(numFrames):
        L.append("frame %d {\n\t" % f)
        t = f / max(1, numFrames - 1)
        vals = []
        for i in range(1, numJoints):
            ang = amp * math.sin(2.0 * math.pi * t * speed + i * phase)
            vals.append("%.8f" % math.sin(ang * 0.5))
        L.append(" ".join(vals))
        L.append("\n}\n\n")
    write(os.path.join(OUT, name + ".md5anim"), "".join(L))


def main():
    # the four-joint chain and its anims ( 1000 ms each: 25 frames at 24, 31 frames at 30 )
    mesh("sk_chain4", 4)
    anim("sk_chain4_bend", 4, 25, 24)
    anim("sk_chain4_bend30", 4, 31, 30, phase=0.7)
    anim("sk_chain3_bend", 3, 25, 24)
    anim("sk_chain5_bend", 5, 25, 24)
    anim("sk_chain4_fr0", 4, 25, 0)
    anim("sk_chain4_long", 4, 241, 24, speed=3.0)          # 10 s, for the long-time and save tests
    # the limits: 1 joint, 256 joints, 257 joints, 6 weights a vertex, weights outside the list
    mesh("sk_j1", 1, weightsPerVert=1)
    anim("sk_j1_idle", 1, 2, 24)
    mesh("sk_j256", 256)
    anim("sk_j256_bend", 256, 25, 24, amp=0.08, phase=0.05)
    mesh("sk_j257", 257)
    mesh("sk_w6", 8, weightsPerVert=6)
    anim("sk_w6_bend", 8, 25, 24, amp=0.6)
    mesh("sk_badweights", 4, badWeights=True)

    safe = """// sk test fixtures ( phase 7, agent sk ): written by phase7/sk/scripts/mkmd5.py
model sk_chain4
{
	mesh	models/sk/sk_chain4.md5mesh
	anim	bend		models/sk/sk_chain4_bend.md5anim
	anim	bendb		models/sk/sk_chain4_bend30.md5anim
	anim	longbend	models/sk/sk_chain4_long.md5anim
}

// S6: synced clips of one length ( 1000 ms ) and other frame counts: clip 0 has 31 frames at 30, clip 1 25 frames at 24
model sk_sync_fr
{
	mesh	models/sk/sk_chain4.md5mesh
	anim	sync	models/sk/sk_chain4_bend30.md5anim, models/sk/sk_chain4_bend.md5anim
}

// S8: three synced clips
model sk_sync3
{
	mesh	models/sk/sk_chain4.md5mesh
	anim	sync	models/sk/sk_chain4_bend.md5anim, models/sk/sk_chain4_bend.md5anim, models/sk/sk_chain4_bend.md5anim
}

// S1: a synced clip with fewer joints than the model
model sk_sync_j3
{
	mesh	models/sk/sk_chain4.md5mesh
	anim	sync	models/sk/sk_chain4_bend.md5anim, models/sk/sk_chain3_bend.md5anim
}

model sk_j1
{
	mesh	models/sk/sk_j1.md5mesh
	anim	idle	models/sk/sk_j1_idle.md5anim
}

model sk_j256
{
	mesh	models/sk/sk_j256.md5mesh
	anim	bend	models/sk/sk_j256_bend.md5anim
}

model sk_w6
{
	mesh	models/sk/sk_w6.md5mesh
	anim	bend	models/sk/sk_w6_bend.md5anim
}
"""
    hazard = """// sk fixtures made to break the engine: parsed only when a test names them
// S2: a frame rate of 0
model sk_hazard_fr0
{
	mesh	models/sk/sk_chain4.md5mesh
	anim	idle	models/sk/sk_chain4_fr0.md5anim
}

// S1: a synced clip with more joints than the model
model sk_hazard_sync_j5
{
	mesh	models/sk/sk_chain4.md5mesh
	anim	sync	models/sk/sk_chain4_bend.md5anim, models/sk/sk_chain5_bend.md5anim
}

// 257 joints
model sk_hazard_j257
{
	mesh	models/sk/sk_j257.md5mesh
}

// S9: the vertices reference weights past numweights
model sk_hazard_badweights
{
	mesh	models/sk/sk_badweights.md5mesh
}
"""
    write(os.path.join(SAVE, "def", "sk_test.def"), safe)
    write(os.path.join(SAVE, "def", "sk_hazard.def"), hazard)


main()
