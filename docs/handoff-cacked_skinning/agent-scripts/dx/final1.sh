#!/bin/bash
# final1.sh EXE : the proof runs on the last Release exe, part 1 ( D3D12 pipelines, digests, a shipped list, Vulkan fight ).
# One game of mine at a time; every line of result goes to final1.out.
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E="$1"
P8="D:/NecroGame/claudespace/rbdoom-unified/build-mx/keep/RBDoom3BFG-pace-8.exe"
SAVE="D:/NecroGame/claudespace/plans/skinning-anim-collision-2026-12-14/testrig/save-dx/base"
BASE="D:/NecroGame/claudespace/plans/skinning-anim-collision-2026-12-14/testrig/base-dx/base"
S="+set com_pauseInBackground 0"
run() { $PY ../tools/rigrun.py dx "$@"; }

echo "== 1. first launch of this exe name ( the driver's cache is empty ), the list of earlier runs is there"
ls -la "$SAVE/generated/pipelines2_dx12.txt" | cut -c20-
run fin-p2-cold alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 $S +set r_pipelineReport 1

echo "== 2. digests and simdTest"
run fin-dig alphalabs4 dx_fin_dig.cfg --exe $E --timeout 200 $S

echo "== 3. the pipeline table: as before ( r_pipelineKeep 0 ), then three launches from no list"
run fin-p2-keep0 alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 $S +set r_pipelineKeep 0 +set r_pipelineReport 1
cp "$SAVE/generated/pipelines2_dx12.txt" pipelines2_dx12.before-final.txt
rm -f "$SAVE/generated/pipelines2_dx12.txt"
run fin-p2-l1 alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 $S +set r_pipelineReport 1
run fin-p2-l2 alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 $S +set r_pipelineReport 1
run fin-p2-l3 alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 $S +set r_pipelineReport 1

echo "== 4. a list in the game's base folder and none in the save folder ( a shipped list )"
mv "$SAVE/generated/pipelines2_dx12.txt" "$BASE/generated/pipelines2_dx12.txt"
run fin-p2-shipped alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 $S +set r_pipelineReport 1
rm -f "$BASE/generated/pipelines2_dx12.txt"
ls -la "$SAVE/generated/pipelines2_dx12.txt" | cut -c20-

echo "== 5. Vulkan: the fight with the frozen exe, then mine from no list, then again ( hold cfg for all three )"
rm -f "$SAVE/generated/pipelines2_vulkan.txt"
run fin-vk-fight-pace8 alphalabs4 dx_p2h_fight.cfg --exe "$P8" --timeout 400 +set r_graphicsAPI vulkan
run fin-vk-fight-a alphalabs4 dx_p2h_fight.cfg --exe $E --timeout 400 $S +set r_graphicsAPI vulkan +set r_pipelineReport 1
run fin-vk-fight-b alphalabs4 dx_p2h_fight.cfg --exe $E --timeout 400 $S +set r_graphicsAPI vulkan +set r_pipelineReport 1
echo "final1 done"
