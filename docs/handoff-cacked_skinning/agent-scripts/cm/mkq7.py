"""mkq7.py VARIANT OUT.map
Writes cm's Q7 test map: the 6-brush room of the rig's p2a.map (544 x 544 x 208), an axial pillar, a pillar turned
30 degrees about z, a ramp (one sloped side) and a slab tilted 7 degrees about x. VARIANT 1 is the map that is
compiled; VARIANT 2 moves the axial pillar by 8 units in x, so that the compiled .cm is out of date (geometry CRC) and
the game rebuilds the collision at the next load."""
import math, sys

MAT = '"textures/base_wall/lfwall2"'
TEX = "( ( 0.03125 0 0 ) ( 0 0.03125 0 ) )"


def brush(planes):
    out = ["{", "brushDef3", "{"]
    for n, d in planes:
        out.append("( %.9g %.9g %.9g %.9g ) %s %s 0 0 0" % (n[0], n[1], n[2], d, TEX, MAT))
    out += ["}", "}"]
    return out


def box(lo, hi):
    return brush([((-1, 0, 0), lo[0]), ((1, 0, 0), -hi[0]), ((0, -1, 0), lo[1]), ((0, 1, 0), -hi[1]),
                  ((0, 0, -1), lo[2]), ((0, 0, 1), -hi[2])])


def plane_through(n, p):
    # n . x + d = 0 through p, the brush on the side n . x + d < 0
    return (n, -(n[0] * p[0] + n[1] * p[1] + n[2] * p[2]))


def turned_pillar(cx, cy, half, z0, z1, deg):
    planes = []
    for k in range(4):
        a = math.radians(deg + 90 * k)
        n = (math.cos(a), math.sin(a), 0.0)
        planes.append(plane_through(n, (cx + n[0] * half, cy + n[1] * half, 0.0)))
    planes.append(((0, 0, -1), z0))
    planes.append(((0, 0, 1), -z1))
    return brush(planes)


def ramp(x0, x1, y0, y1, z1):
    # bottom at z = 0, rising from y0 to z1 at y1
    s = math.hypot(y1 - y0, z1)
    n = (0.0, -z1 / s, (y1 - y0) / s)
    return brush([((-1, 0, 0), x0), ((1, 0, 0), -x1), ((0, 1, 0), -y1), ((0, 0, -1), 0.0),
                  plane_through(n, (0.0, y0, 0.0))])


def tilted_slab(x0, x1, y0, y1, zc, thick, deg):
    a = math.radians(deg)
    up = (0.0, -math.sin(a), math.cos(a))
    return brush([((-1, 0, 0), x0), ((1, 0, 0), -x1),
                  plane_through((0.0, math.cos(a), math.sin(a)), (0.0, y1, zc)),
                  plane_through((0.0, -math.cos(a), -math.sin(a)), (0.0, y0, zc)),
                  plane_through(up, (0.0, 0.0, zc + thick / 2)),
                  plane_through((0.0, -up[1], -up[2]), (0.0, 0.0, zc - thick / 2))])


variant = int(sys.argv[1])
shift = 8.0 if variant == 2 else 0.0
lines = ["Version 2", "{", '"classname" "worldspawn"']
lines += box((-272, -272, -16), (272, 272, 0))          # floor
lines += box((-272, -272, 192), (272, 272, 208))        # ceiling
lines += box((-272, -272, 0), (-256, 272, 192))         # walls
lines += box((256, -272, 0), (272, 272, 192))
lines += box((-256, -272, 0), (256, -256, 192))
lines += box((-256, 256, 0), (256, 272, 192))
lines += box((-32 + shift, 64, 0), (32 + shift, 128, 192))   # axial pillar
lines += turned_pillar(-128, -64, 24, 0, 192, 30)
lines += ramp(96, 224, -200, -40, 64)
lines += tilted_slab(-224, -96, 96, 224, 96, 8, 7)
lines += ["}", "{", '"classname" "info_player_start"', '"name" "start"', '"origin" "0 -128 8"', '"angle" "90"', "}",
          "{", '"classname" "light"', '"name" "q7_light"', '"origin" "0 0 150"', '"light_radius" "400 400 300"',
          '"_color" "1 1 1"', "}"]
open(sys.argv[2], "w", newline="\n").write("\n".join(lines) + "\n")
print("wrote", sys.argv[2], "variant", variant)
