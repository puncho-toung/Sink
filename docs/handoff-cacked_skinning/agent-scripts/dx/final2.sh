#!/bin/bash
# final2.sh EXE : the proof runs on the last Release exe, part 2 ( 20 quits, pictures, pacing, memory, removal, the pause cvar ).
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E="$1"
P8="D:/NecroGame/claudespace/rbdoom-unified/build-mx/keep/RBDoom3BFG-pace-8.exe"
S="+set com_pauseInBackground 0"
run() { $PY ../tools/rigrun.py dx "$@"; }

echo "== 6. twenty quits on D3D12 ( 8 plain, 4 after vid_restart, 4 while an Optick capture runs after a save, 2 after a capture and two saves, 2 from the menu ), then 2 on Vulkan"
for i in 1 2 3 4 5 6 7 8; do run fin-q-plain-$i alphalabs4 dx_q_plain.cfg --exe $E --timeout 200 $S; done
for i in 1 2 3 4; do run fin-q-vidrestart-$i alphalabs4 dx_q_vidrestart.cfg --exe $E --timeout 200 $S; done
for i in 1 2 3 4; do run fin-q-optick-$i alphalabs4 dx_p5_optick.cfg --exe $E --timeout 200 $S; done
for i in 1 2; do run fin-q-optick2-$i alphalabs4 dx_q_optick2.cfg --exe $E --timeout 200 $S; done
for i in 1 2; do run fin-q-menu-$i - dx_q_menu.cfg --exe $E --timeout 200 $S; done
for i in 1 2; do run fin-q-vk-$i alphalabs4 dx_q_plain.cfg --exe $E --timeout 200 $S +set r_graphicsAPI vulkan; done

echo "== 7. pictures: three fixed views, the frozen exe twice and mine twice on D3D12, once each on Vulkan ( one tic a frame, hold cfgs )"
run fin-pic-p8a alphalabs4 dx_pich_p8a.cfg --exe "$P8" --timeout 300 +set com_fixedTic 1
run fin-pic-p8b alphalabs4 dx_pich_p8b.cfg --exe "$P8" --timeout 300 +set com_fixedTic 1
run fin-pic-mA alphalabs4 dx_pich_mA.cfg --exe $E --timeout 300 $S +set com_fixedTic 1
run fin-pic-mB alphalabs4 dx_pich_mB.cfg --exe $E --timeout 300 $S +set com_fixedTic 1
run fin-pic-vkp8 alphalabs4 dx_pich_vkp8.cfg --exe "$P8" --timeout 300 +set com_fixedTic 1 +set r_graphicsAPI vulkan
run fin-pic-vkm alphalabs4 dx_pich_vkm.cfg --exe $E --timeout 300 $S +set com_fixedTic 1 +set r_graphicsAPI vulkan

echo "== 8. pacing on the last exe ( these cfgs hold the focus state themselves )"
$PY dxrig.py fin-p1-late2 alphalabs4 dx_p1_late2.cfg --exe $E --timeout 300 +set r_swapInterval 1 2>&1 | tail -1
$PY dxrig.py fin-p1-statesA alphalabs4 dx_p1_statesA.cfg --exe $E --timeout 300 +set r_swapInterval 1 2>&1 | tail -1
$PY dxrig.py fin-p1-statesB alphalabs4 dx_p1_statesB.cfg --exe $E --timeout 300 +set r_swapInterval 1 2>&1 | tail -1
$PY dxrig.py fin-p1-step alphalabs4 dx_p1_step.cfg --exe $E --timeout 300 +set r_swapInterval 1 2>&1 | tail -1
$PY dxrig.py fin-p1-step2 alphalabs4 dx_p1_step2.cfg --exe $E --timeout 300 +set r_swapInterval 1 2>&1 | tail -1

echo "== 9. memory: seven loads, vid_restart, reloadImages on D3D12 from outside; forty loads on Vulkan; forty on D3D12"
$PY memwatch.py fin-mem-dx alphalabs4 dx_p4_mem.cfg --exe $E --timeout 500 $S
run fin-mem40-vk alphalabs4 dx_p4_mem40.cfg --exe $E --timeout 900 $S +set r_graphicsAPI vulkan
run fin-mem40-dx alphalabs4 dx_p4_mem40.cfg --exe $E --timeout 900 $S

echo "== 10. a removed device"
run fin-remove alphalabs4 dx_p3_remove.cfg --exe $E --timeout 60 $S

echo "== 11. the pause cvar: a posted focus loss with the default and with 0"
$PY dxrig.py fin-pause-default alphalabs4 dx_p8_pause.cfg --exe $E --timeout 200 +set r_swapInterval 1 +set r_dxPaceReport 1 2>&1 | tail -1
$PY dxrig.py fin-pause-0 alphalabs4 dx_p8_pause.cfg --exe $E --timeout 200 +set r_swapInterval 1 +set r_dxPaceReport 1 +set com_pauseInBackground 0 2>&1 | tail -1

echo "== 12. binding sets on the last exe"
run fin-bind alphalabs4 dx_p6_bind.cfg --exe $E --timeout 300 $S
echo "final2 done"
