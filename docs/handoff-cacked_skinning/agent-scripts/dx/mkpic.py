"""mkpic.py : the cfgs of the picture comparison (three fixed views: alphalabs4's start, a fight frame with time stopped, the main menu).
One cfg a run, because the screenshots' folder is in the cfg: dx_pic_<label>.cfg writes base-dx\\base\\dxpic\\<label>\\{start,fight,menu}.
Run each with +set com_fixedTic 1, so that a wait of N frames is N game tics whatever the window's focus does."""
import os, sys
B = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-dx\base"
for label in sys.argv[1:]:
    f = "dxpic/" + label
    o = ["com_showFPS 0", "god", "notarget", "g_infiniteAmmo 1", "give weapon_plasmagun", "wait 10",
         'script $player1.selectWeapon( "weapon_plasmagun" )', "wait 90",
         "echo == pic start", "setviewpos -3620 1960 -212 0", "wait 120", "g_stopTime 1", "wait 30", "screenshot %s/start" % f, "wait 5", "g_stopTime 0", "wait 5",
         "echo == pic fight",
         'spawn monster_zsec_machinegun origin "-3413 2000 -280" angle 191', "wait 4",
         'spawn monster_demon_imp origin "-3444 2075 -280" angle 213', "wait 4",
         'spawn monster_zsec_shotgun origin "-3502 2134 -280" angle 236', "wait 4",
         'spawn monster_zsec_pistol origin "-3400 1900 -280" angle 170', "wait 4",
         'script "float i; entity w; for( i = 0; i < 20; i++ ) { w = $player1.getWeaponEntity(); w.launchProjectiles( 1, 2, 0, 1, 1 ); sys.wait( 0.16 ); }"',
         "wait 150", "g_stopTime 1", "wait 30", "screenshot %s/fight" % f, "wait 5", "g_stopTime 0", "killMonsters", "wait 30",
         "echo == pic menu", "disconnect", "wait 300", "screenshot %s/menu" % f, "wait 5", "quit"]
    p = os.path.join(B, "dx_pic_%s.cfg" % label)
    open(p, "w", encoding="latin-1", newline="\n").write("\n".join(o) + "\n")
    print(p)
