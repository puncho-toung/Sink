"""mkcost.py: writes the scene cfgs that count what a rotation's culls save (cm_cost_<mode>.cfg) and cm_fight72.cfg,
a copy of fight_spawn72.cfg whose monsters carry names (cm_m_1 ... cm_m_72) and with com_pause 0 after each wait, into
save-cm\\base. Every wait is cut into steps of 30 frames with com_pause 0 between them: a game window that loses focus
pauses the game (win_wndproc.cpp sets com_pause).

Scenes: 40 ragdoll imps (rag_body.cfg's spawns); 36 moveables of the classes alphalabs4 uses, spawned asleep in the air
( nodrop: a spawned moveable is otherwise dropped to the floor and put to rest at once, with no dynamics ) with a spin,
then woken one by one ( trigger ); heavy.cfg's 72 monsters, their fight, then each killed by damage (killMonsters removes
monsters, it makes no ragdolls) and their ragdolls."""
import os, re
SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-cm\base"
MODES = {
    "stock": [],
    "nocull": ["cm_testNoRotationCull 1", "cm_testFixBehindPlane 1"],
    "sound": ["cm_testSoundRotationCull 1", "cm_testFixBehindPlane 1"],
}

def wait(n, out):
    while n > 0:
        step = min(30, n)
        out.append("wait %d" % step)
        out.append("com_pause 0")
        n -= step

def census(label, out):
    out.append("echo == %s" % label)
    out.append("clipCensus")
    out.append("clipCensus reset")
    out.append("cm_propertyTest rotcounts reset")

def reset(out):
    out.append("clipCensus reset")
    out.append("cm_propertyTest rotcounts reset")

RAGDOLLS = [
    (-3560, 1960, -220, 0), (-3531, 2024, -170, 36), (-3570, 2112, -120, 72), (-3684, 2159, -220, 108),
    (-3668, 1995, -170, 144), (-3730, 1960, -120, 180), (-3749, 1865, -220, 216), (-3684, 1760, -170, 252),
    (-3601, 1902, -120, 288), (-3531, 1895, -220, 324), (-3460, 1960, -170, 0), (-3450, 2083, -120, 36),
    (-3601, 2017, -220, 72), (-3653, 2064, -170, 108), (-3749, 2054, -120, 144), (-3830, 1960, -220, 180),
    (-3668, 1924, -170, 216), (-3653, 1855, -120, 252), (-3570, 1807, -220, 288), (-3450, 1836, -170, 324),
    (-3560, 1960, -120, 0), (-3531, 2024, -220, 36), (-3570, 2112, -170, 72), (-3684, 2159, -120, 108),
    (-3668, 1995, -220, 144), (-3730, 1960, -170, 180), (-3749, 1865, -120, 216), (-3684, 1760, -220, 252),
    (-3601, 1902, -170, 288), (-3531, 1895, -120, 324), (-3460, 1959, -220, 0), (-3450, 2083, -170, 36),
    (-3601, 2017, -120, 72), (-3653, 2064, -220, 108), (-3749, 2054, -170, 144), (-3830, 1960, -120, 180),
    (-3668, 1924, -220, 216), (-3653, 1855, -170, 252), (-3570, 1807, -120, 288), (-3450, 1836, -220, 324),
]
# the moveable classes alphalabs4 itself uses (their models load), no exploding barrels
MOVEABLES = ["moveable_cartonbox1", "moveable_cartonbox2", "moveable_barrel3", "moveable_cartonbox4", "moveable_chair2",
             "moveable_cartonbox8", "moveable_base_brick", "moveable_cartonbox6", "moveable_cartonbox5", "moveable_keyboard1"]

def scene(mode):
    out = ["com_pause 0"] + MODES[mode] + ["god", "g_clipProfile 2"]
    wait(30, out)
    # ragdolls: rag_body.cfg's 40 imps
    out.append("setviewpos -3820 1960 -280 0")
    wait(30, out)
    reset(out)
    for i, (x, y, z, a) in enumerate(RAGDOLLS):
        out.append('spawn env_ragdoll_imp origin "%d %d %d" angle %d' % (x, y, z, a))
        if i % 4 == 3:
            wait(2, out)
    wait(150, out)
    census("ragdolls falling", out)
    wait(300, out)
    reset(out)
    wait(200, out)
    census("ragdolls settled", out)
    # moveables: 36 spawned asleep in three layers with a spin, then woken
    out.append("map alphalabs4")
    wait(120, out)
    out += ["com_pause 0", "god", "setviewpos -3820 1960 -280 0"]
    wait(30, out)
    k = 0
    for z in (-200, -130, -60):
        for dx in (0, 40, 80, 120):
            for dy in (-40, 0, 40):
                spin = ((k * 53) % 13 - 6, (k * 31) % 13 - 6, (k * 17) % 13 - 6)	# radians a second ( idPhysics_RigidBody )
                out.append('spawn %s origin "%d %d %d" angle %d name cm_mv_%d nodrop 1 init_avelocity "%d %d %d"' %
                           (MOVEABLES[k % len(MOVEABLES)], -3620 + dx, 1960 + dy, z, (k * 37) % 360, k, spin[0], spin[1], spin[2]))
                k += 1
    wait(5, out)
    reset(out)
    for i in range(k):
        out.append("trigger cm_mv_%d" % i)
    wait(300, out)
    census("moveables falling", out)
    wait(300, out)
    census("moveables settled", out)
    # heavy.cfg: 72 monsters, their fight, their ragdolls
    out.append("map alphalabs4")
    wait(120, out)
    # cm_fight72 (fight_spawn72) turns god mode on itself: a second "god" would turn it off and the player would die
    out += ["com_pause 0", "exec cm_fight72"]
    wait(300, out)
    out.append("setviewpos -3620 1960 -280 0")
    wait(60, out)
    reset(out)
    wait(400, out)
    census("heavy fight", out)
    for i in range(1, 73):
        out.append("damage cm_m_%d 10000" % i)
    wait(150, out)
    census("heavy ragdolls", out)
    wait(300, out)
    reset(out)
    wait(300, out)
    census("heavy settled", out)
    out.append("quit")
    return out

for mode in MODES:
    with open(os.path.join(SAVE, "cm_cost_%s.cfg" % mode), "wb") as f:
        f.write(("\r\n".join(scene(mode)) + "\r\n").encode("ascii"))

# cm_fight72.cfg: fight_spawn72.cfg with a name on each monster and com_pause 0 after each wait
src = open(os.path.join(SAVE, "fight_spawn72.cfg"), "rb").read().decode("ascii").replace("\r\n", "\n").split("\n")
out = []
n = 0
for line in src:
    if not line.strip():
        continue
    if line.startswith("spawn monster_"):
        n += 1
        line = line + " name cm_m_%d" % n
    out.append(line)
    if line.strip().startswith("wait"):
        out.append("com_pause 0")
with open(os.path.join(SAVE, "cm_fight72.cfg"), "wb") as f:
    f.write(("\r\n".join(out) + "\r\n").encode("ascii"))
print("written: cm_cost_stock.cfg cm_cost_nocull.cfg cm_cost_sound.cfg cm_fight72.cfg (%d monsters named)" % n)
