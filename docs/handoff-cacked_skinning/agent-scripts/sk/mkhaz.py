"""mkhaz.py: writes the hazard cfgs sk_h*.cfg into save-sk/base: each spawns one fixture as the test model, plays its
anim, sets a synced clip weight where the fault needs one, waits, and quits. One fault a run: some of them end the
process."""
import os
SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"
cases = {
    "h6":   ("sk_sync_fr", "sync", ["testSyncedWeight 1 1.0"]),           # S6: synced clips with other frame counts
    "h1a":  ("sk_sync_j3", "sync", ["testSyncedWeight 1 1.0"]),           # S1: a synced clip with fewer joints
    "h1b":  ("sk_hazard_sync_j5", "sync", ["testSyncedWeight 1 1.0"]),    # S1: a synced clip with more joints
    "h8":   ("sk_sync3", "sync", ["testSyncedWeight 2 0.5", "testSyncedWeight 3 0.5"]),  # S8
    "h2":   ("sk_hazard_fr0", "idle", []),                                 # S2: frame rate 0
    "h9":   ("sk_hazard_badweights", None, []),                            # S9: weights past numweights
    "h257": ("sk_hazard_j257", None, []),                                  # 257 joints
}
for name, (model, anim, extra) in cases.items():
    L = ["// sk phase 7 hazard %s: %s ( written by phase7/sk/scripts/mkhaz.py )" % (name, model), "wait 30", "god",
         "g_testModelAnimate 0", "echo == %s testModel" % name, "testModel %s" % model, "wait 5"]
    if anim:
        L += ["echo == %s testAnim" % name, "testAnim %s" % anim, "wait 10"]
    for e in extra:
        L += ["echo == %s %s" % (name, e), e, "wait 2"]
    L += ["wait 60", "echo == %s done" % name, "quit", ""]
    p = os.path.join(SAVE, "sk_%s.cfg" % name)
    open(p, "w", newline="\n").write("\n".join(L))
    print("wrote", p)
