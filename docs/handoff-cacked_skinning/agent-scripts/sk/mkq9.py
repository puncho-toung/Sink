"""mkq9.py: the cfgs of Q9 ( binding sets of skinned draws with 300 animated models ), written into save-sk\\base.
sk_q9m.cfg  : 300 test models of six monster types ( other joint counts ), each looping its idle anim, in view; then
              three windows of 300 frames with the model jobs in parallel ( r_useParallelAddModels 1, the default ),
              two with the jobs serial ( 0 ), one parallel again; skinCensus after each window.
sk_q9u.cfg  : the same with 300 models of one type ( one joint count ), parallel only.
Each cfg execs its spawn lists ( sk_q9m1/2, sk_q9u1/2 ): one file stays under 20 KB."""
import os

SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"
MIXED = ["monster_demon_imp", "monster_zombie_fat", "monster_zsec_pistol", "monster_demon_maggot",
         "monster_demon_trite", "monster_demon_pinky"]


def spawns(types, first, count):
    out = []
    for i in range(first, first + count):
        out += ["testModel " + types[i % len(types)], "testAnim idle", "wait 2", "keepTestModel"]
    out.append("echo == %d models" % (first + count))
    return out


def window(label):
    return ["skinCensus reset", "wait 300", "echo == " + label, "skinCensus"]


def main_cfg(tag, title, phases):
    lines = ["// sk phase 7, Q9: " + title + " ( written by phase7/sk/scripts/mkq9.py )",
             "wait 30", "god", "notarget", "com_showFPS 0", "g_testModelAnimate 0", "g_testModelBlend 0",
             "r_skinProfile 1", "setviewpos 1416 -772 -284 0", "wait 10",
             "exec sk_q9%s1.cfg" % tag, "exec sk_q9%s2.cfg" % tag, "wait 60"]
    lines += phases + ["echo == q9 done", "wait 5", "quit"]
    return lines


def write(name, lines):
    text = "\n".join(lines) + "\n"
    assert len(text) < 20000, (name, len(text))
    with open(os.path.join(SAVE, name), "w", newline="\n") as f:
        f.write(text)
    print(name, len(text), "bytes")


write("sk_q9m1.cfg", spawns(MIXED, 0, 150))
write("sk_q9m2.cfg", spawns(MIXED, 150, 150))
write("sk_q9m.cfg", main_cfg("m", "300 animated models of six types", window("parallel w1") + window("parallel w2")
                             + window("parallel w3") + ["r_useParallelAddModels 0", "wait 30"]
                             + window("serial w4") + window("serial w5")
                             + ["r_useParallelAddModels 1", "wait 30"] + window("parallel w6")))
write("sk_q9u1.cfg", spawns(["monster_zombie_fat"], 0, 150))
write("sk_q9u2.cfg", spawns(["monster_zombie_fat"], 150, 150))
write("sk_q9u.cfg", main_cfg("u", "300 animated models of one type", window("parallel w1") + window("parallel w2")
                             + window("parallel w3")))
