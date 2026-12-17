#!/bin/bash
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E=../bin/dx-15.exe
$PY ../tools/rigrun.py dx p6-g2-grow-dx-15 - dx_p6_g2_grow_dx.cfg --exe $E --timeout 600 +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-g2-plain-dx-15 - dx_p6_g2_plain_dx.cfg --exe $E --timeout 600 +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-g2-grow-vk-15 - dx_p6_g2_grow_vk.cfg --exe $E --timeout 600 +set r_graphicsAPI vulkan +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-g2-plain-vk-15 - dx_p6_g2_plain_vk.cfg --exe $E --timeout 600 +set r_graphicsAPI vulkan +set r_staticVerify 1
echo batch5 done
