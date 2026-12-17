#!/bin/bash
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E=../bin/dx-12.exe
F="D:/NecroGame/claudespace/rbdoom-unified/build-mx/keep/RBDoom3BFG-pace-8.exe"
G="D:/NecroGame/claudespace/plans/skinning-anim-collision-2026-12-14/testrig/save-dx/base/generated"
rm -f "$G/pipelines2_vulkan.txt"
$PY ../tools/rigrun.py dx vk-fight-pace8 alphalabs4 dx_p2_fight.cfg --exe "$F" --timeout 400 +set r_graphicsAPI vulkan 2>&1 | tail -1
$PY ../tools/rigrun.py dx vk-fight-12a alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 +set r_graphicsAPI vulkan +set r_pipelineReport 1 2>&1 | tail -1
$PY ../tools/rigrun.py dx vk-fight-12b alphalabs4 dx_p2_fight.cfg --exe $E --timeout 400 +set r_graphicsAPI vulkan +set r_pipelineReport 1 2>&1 | tail -1
echo batch3 done
