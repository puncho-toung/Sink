#!/bin/bash
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E=../bin/dx-12.exe
$PY ../tools/rigrun.py dx p6-grow-dx-12 - dx_p6_grow_dx.cfg --exe $E --timeout 500 +set r_staticIndexMB 8 +set r_staticVertexMB 8 +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-plain-dx-12 - dx_p6_plain_dx.cfg --exe $E --timeout 500 +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-grow-vk-12 - dx_p6_grow_vk.cfg --exe $E --timeout 500 +set r_graphicsAPI vulkan +set r_staticIndexMB 8 +set r_staticVertexMB 8 +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-plain-vk-12 - dx_p6_plain_vk.cfg --exe $E --timeout 500 +set r_graphicsAPI vulkan +set r_staticVerify 1
echo batch4 done
