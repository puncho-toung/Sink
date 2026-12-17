#!/bin/bash
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
D="D:/NecroGame/claudespace/plans/skinning-anim-collision-2026-12-14/testrig/base-dx/base/dxshots"
E=../bin/dx-15.exe
$PY ../tools/rigrun.py dx p6-g2h-plain-vk-15 - dx_p6_g2h_plain_vk.cfg --exe $E --timeout 600 +set r_graphicsAPI vulkan +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6-g2h-plain-dx-15 - dx_p6_g2h_plain_dx.cfg --exe $E --timeout 600 +set r_staticVerify 1
$PY ../tools/rigrun.py dx p6h-bind-15 alphalabs4 dx_p6h_bind.cfg --exe $E --timeout 400
$PY memwatch.py p4h-mem-dx-14 alphalabs4 dx_p4h_mem.cfg --exe ../bin/dx-14.exe --timeout 500
$PY memwatch.py p4h-mem-dx-15 alphalabs4 dx_p4h_mem.cfg --exe $E --timeout 500
$PY memwatch.py p4h-mem-vk-08 alphalabs4 dx_p4h_mem_vk.cfg --exe ../bin/dx-08.exe --timeout 500 +set r_graphicsAPI vulkan
$PY memwatch.py p4h-mem-vk-15 alphalabs4 dx_p4h_mem_vk.cfg --exe $E --timeout 500 +set r_graphicsAPI vulkan
echo batch6 done
