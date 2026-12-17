"""mkgrow.py : writes the static-buffer growth cfgs (item 6, static buffers) into save-dx\\base.
dx_p6_grow_<api>.cfg : the sets start at 8 MiB (launch with +set r_staticIndexMB 8 +set r_staticVertexMB 8), the caps are
raised in the console, and the author's test pads and fills make each set grow at each of three level loads.
dx_p6_plain_<api>.cfg : the same walk with no pad and no fill (launch without the two +set), the control for the pictures."""
import os
B = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-dx\base"
src = open(os.path.join(B, "dx_p2_fight.cfg"), encoding="latin-1").read().split("\n")
fight1 = src[0:53]            # god ... the eight turns, before listPipelineCreates
assert fight1[0].startswith("com_showFPS") and src[53].startswith("listPipelineCreates"), (fight1[0], src[53])
fight2 = ["god", "g_infiniteAmmo 1", "give weapon_plasmagun", "wait 10", 'script $player1.selectWeapon( "weapon_plasmagun" )', "wait 60",
          "spawn monster_demon_imp", "wait 20", "spawn monster_zsec_pistol", "wait 20", "spawn monster_zsec_shotgun", "wait 20",
          'script "float i; entity w; for( i = 0; i < 40; i++ ) { w = $player1.getWeaponEntity(); w.launchProjectiles( 1, 2, 0, 1, 1 ); sys.wait( 0.16 ); }"',
          "wait 420", "killMonsters", "wait 60"]
for api in ("dx", "vk"):
    for kind in ("grow", "plain"):
        shots = "dxshots/%s_%s" % (kind, api)
        grow = kind == "grow"
        o = ["echo == %s A: first map" % kind]
        if grow: o += ["r_staticIndexMB 4095", "r_staticVertexMB 1024", 'r_staticArenaTestPadMB "7 7"']
        o += ["devmap game/alphalabs4", "wait 200", "setviewpos -3620 1960 -212 0", "wait 100", "screenshot %s/a_start" % shots, "wait 5"]
        o += fight1
        o += ["killMonsters", "wait 30", "testStaticVerify", "echo == %s B: second map" % kind]
        # the caps again: when the profile is read ( at the first map ) the command line's +set are applied again ( PlayerProfile.cpp:203 )
        if grow: o += ["r_staticIndexMB 4095", "r_staticVertexMB 1024", 'r_staticArenaTestPadMB "255 255"']
        o += ["devmap game/admin", "wait 300", "screenshot %s/b_admin" % shots, "wait 5"] + fight2
        o += ["testStaticVerify", "echo == %s C: first map again" % kind]
        if grow: o += ["r_staticIndexMB 4095", "r_staticVertexMB 1024", 'r_staticArenaTestPadMB ""', 'r_staticArenaTestFillMB "1 -1 1"']
        o += ["devmap game/alphalabs4", "wait 200", "setviewpos -3620 1960 -212 0", "wait 100", "screenshot %s/c_start" % shots, "wait 5", "testStaticVerify"]
        o += ["echo == %s D: the check must find damage" % kind, "testStaticDamage", "testStaticVerify", "testStaticDamage vertex", "testStaticVerify",
              "echo == %s end" % kind, "quit"]
        p = os.path.join(B, "dx_p6_%s_%s.cfg" % (kind, api))
        open(p, "w", encoding="latin-1", newline="\n").write("\n".join(o) + "\n")
        print(p, os.path.getsize(p), "bytes")
