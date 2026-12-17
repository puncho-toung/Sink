"""mkq5.py: writes sk_q5_<label>.cfg into save-sk/base for the CPU/GPU skinning pictures ( Q5 ). label names the run
( dx1, dx2, vk1, vk2 ): the pictures go to debug/sk/q5_<label>_*.png. The model holds frame 40 of its idle anim ( frame by
frame mode ); the camera sees it and its shadow. After each change of r_useGPUSkinning one picture is taken before the
pose is rebuilt ( what the kept snapshot draws ) and one after ( nextFrame + prevFrame rebuild the same frame )."""
import os, sys

SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"


def cfg(label, model="monster_zombie_fat2", anim="idle", frame=40):
    L = ["// sk phase 7, Q5: CPU against GPU skinning, run %s ( written by phase7/sk/scripts/mkq5.py )" % label,
         "wait 30", "god", "notarget", "com_showFPS 0", "g_showHud 0", "ui_showGun 0", "g_testModelBlend 0",
         "g_testModelAnimate 3", "r_useGPUSkinning 1", "setviewpos 1416 -772 -284 0", "wait 10",
         "testModel %s" % model, "testAnim %s" % anim, "wait 5"]
    L += ["nextFrame"] * frame
    L += ["wait 30", "setviewpos 1440 -840 -270 40 20", "wait 400"]
    shot = lambda n: "screenshot debug/sk/q5_%s_%s.png" % (label, n)
    L += [shot("gpu1"), "wait 30", shot("gpu2"),
          "r_useGPUSkinning 0", "wait 30", shot("cpu_kept"),
          "nextFrame", "wait 2", "prevFrame", "wait 30", shot("cpu"),
          "skinDump debug/sk/q5_%s_dump_cpu.txt" % label,
          "r_useGPUSkinning 1", "wait 30", shot("gpu_kept"),
          "nextFrame", "wait 2", "prevFrame", "wait 30", shot("gpu3"),
          "skinDump debug/sk/q5_%s_dump_gpu.txt" % label,
          "wait 5", "quit", ""]
    path = os.path.join(SAVE, "sk_q5_%s.cfg" % label)
    open(path, "w", newline="\n").write("\n".join(L))
    print("wrote", path)


for label in sys.argv[1:] or ["dx1", "dx2", "vk1", "vk2"]:
    cfg(label)
