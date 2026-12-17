"""mkst.py VARIANT OUT.map
The director's stale test map of phase7\\main\\t_cm.py (boxmap), text for text: a room 544 x 544 x 224 of six brushes
and a pillar. VARIANT solid: the pillar of base_wall/lfwall2, half 20 (what is compiled); nonsolid: the pillar's six
sides textures/common/nonsolid (the change the director's run -2 and -3 load); big: nonsolid, half 60 (run -4).
Written with CRLF line ends as t_cm.py writes it."""
import sys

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


def ent(body="", **k):
    return "{\n" + "".join('"%s" "%s"\n' % i for i in k.items()) + body + "}\n"


def boxmap(path, pillarTex=T, half=20):
    r, h, t = 256, 192, 16
    w = (box((-r-t, -r-t, -t), (r+t, r+t, 0)) + box((-r-t, -r-t, h), (r+t, r+t, h+t)) + box((-r-t, -r-t, 0), (-r, r+t, h)) + box((r, -r-t, 0), (r+t, r+t, h))
         + box((-r, -r-t, 0), (r, -r, h)) + box((-r, r, 0), (r, r+t, h)) + box((-half, 100 - half, 0), (half, 100 + half, h), pillarTex))
    s = "// Game: Doom 3 BFG\n// Format: Doom3 (Valve)\n// entity 0\n" + ent(w, classname="worldspawn", **{"mapversion": "220"})
    s += "// entity 1\n" + ent(classname="info_player_start", name="start", origin="0 -128 8", angle="90")
    s += "// entity 2\n" + ent(classname="light", name="l1", origin="0 0 150", light_radius="400 400 300", _color="1 1 1")
    open(path, "w", newline="\r\n").write(s)


variant, out = sys.argv[1], sys.argv[2]
if variant == "solid":
    boxmap(out)
elif variant == "nonsolid":
    boxmap(out, "textures/common/nonsolid")
elif variant == "big":
    boxmap(out, "textures/common/nonsolid", 60)
else:
    sys.exit(__doc__)
print("wrote", out, variant)
