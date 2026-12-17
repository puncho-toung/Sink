"""mkgrow2.py : the static sets' growth test for the sets that start small (item 6, static buffers), into save-dx\\base.
dx_p6_g2_grow_<api>.cfg : seven level loads; the author's test pads make both sets grow at each of the first five ( 16 -> 32 -> 64 ->
128 -> 256 -> 512 MiB ) with the level's own blocks behind the pad, a fill makes the sixth load's interactions grow the index set, and
a fill makes reloadModels grow it in play. r_staticVerify 1 reads every block back after each load and each testStaticVerify.
dx_p6_g2_plain_<api>.cfg : the same walk with no pad and no fill: the control for the pictures and for what a stock level does."""
import os
B = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-dx\base"
src = open(os.path.join(B, "dx_p2_fight.cfg"), encoding="latin-1").read().split("\n")
fight1 = src[1:53]            # god ... the eight turns, before listPipelineCreates
assert src[0].startswith("com_showFPS") and src[53].startswith("listPipelineCreates"), (src[0], src[53])
fight2 = ["god", "g_infiniteAmmo 1", "give weapon_plasmagun", "wait 10", 'script $player1.selectWeapon( "weapon_plasmagun" )', "wait 60",
          "spawn monster_demon_imp", "wait 20", "spawn monster_zsec_pistol", "wait 20", "spawn monster_zsec_shotgun", "wait 20",
          'script "float i; entity w; for( i = 0; i < 40; i++ ) { w = $player1.getWeaponEntity(); w.launchProjectiles( 1, 2, 0, 1, 1 ); sys.wait( 0.16 ); }"',
          "wait 420", "killMonsters", "wait 60"]
def shot(folder, name, view):
    o = ["com_showFPS 0", "ui_showGun 0", "g_showHud 0"]
    if view: o += ["setviewpos " + view]
    o += ["wait 60", "g_stopTime 1", "wait 60", "screenshot %s/%s" % (folder, name), "wait 5", "screenshot %s/%s_again" % (folder, name), "wait 5",
          "g_stopTime 0", "ui_showGun 1", "g_showHud 1"]
    return o
A4 = "-3620 1960 -212 0"
for api in ("dx", "vk"):
    for kind in ("grow", "plain"):
        f = "dxshots/g2_%s_%s" % (kind, api)
        grow = kind == "grow"
        o = []
        def load(tag, what, mapname, pad=None, fill=None):
            o.append("echo == g2 %s: %s" % (tag, what))
            if grow:
                o.append('r_staticArenaTestPadMB "%s"' % (pad or ""))
                o.append('r_staticArenaTestFillMB "%s"' % (fill or ""))
            o.extend(["devmap " + mapname, "wait 200" if "alphalabs4" in mapname else "wait 300"])
        load("A", "alphalabs4, pads 15 15", "game/alphalabs4", pad="15 15")
        o += shot(f, "a", A4) + fight1 + ["killMonsters", "wait 30", "testStaticVerify"]
        load("B", "admin, pads 31 31", "game/admin", pad="31 31")
        o += shot(f, "b", None) + fight2 + ["testStaticVerify"]
        load("C", "alphalabs4, pads 63 63", "game/alphalabs4", pad="63 63")
        o += shot(f, "c", A4) + ["testStaticVerify"]
        load("D", "admin, pads 127 127", "game/admin", pad="127 127")
        o += shot(f, "d", None) + ["testStaticVerify"]
        load("E", "alphalabs4, pads 255 255", "game/alphalabs4", pad="255 255")
        o += shot(f, "e", A4) + ["testStaticVerify"]
        load("F", "admin, the index set full after the uploads: the interactions grow it", "game/admin", fill="0 -1")
        o += shot(f, "f", None) + ["testStaticVerify"]
        load("G", "alphalabs4, the index set full after the load: reloadModels grows it in play", "game/alphalabs4", fill="-1 0")
        o += shot(f, "g", A4)
        if grow: o += ['r_staticArenaTestFillMB ""']
        o += ["reloadModels all", "wait 120"] + shot(f, "h", A4) + ["testStaticVerify"]
        o += ["echo == g2 H: the check must find damage", "testStaticDamage", "testStaticVerify", "testStaticDamage vertex", "testStaticVerify",
              "echo == g2 end", "quit"]
        p = os.path.join(B, "dx_p6_g2_%s_%s.cfg" % (kind, api))
        open(p, "w", encoding="latin-1", newline="\n").write("\n".join(o) + "\n")
        print(p, os.path.getsize(p), "bytes")
