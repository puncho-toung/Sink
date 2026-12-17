#!/bin/bash
# final3.sh EXE DEBUGEXE : the Debug round ( f_dbg.cfg, the rig's own ) on D3D12 and Vulkan, the static sets' growth test in the
# Debug build, and the growth test once more on the last Release exe, both APIs.
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E="$1"; D="$2"
S="+set com_pauseInBackground 0"
run() { $PY ../tools/rigrun.py dx "$@"; }
echo "== 13. the Debug round, D3D12"
run fin-dbg-dx alphalabs4 f_dbg.cfg --exe $D --timeout 1500 $S
echo "== 14. the Debug round, Vulkan"
run fin-dbg-vk alphalabs4 f_dbg.cfg --exe $D --timeout 1500 $S +set r_graphicsAPI vulkan
echo "== 15. the static sets' growth in the Debug build, D3D12"
run fin-dbg-grow-dx - dx_p6_g2_grow_dx.cfg --exe $D --timeout 2400 $S +set r_staticVerify 1
echo "== 16. the growth test on the last Release exe, both APIs"
run fin-g2-grow-dx - dx_p6_g2_grow_dx.cfg --exe $E --timeout 900 $S +set r_staticVerify 1
run fin-g2-grow-vk - dx_p6_g2_grow_vk.cfg --exe $E --timeout 900 $S +set r_graphicsAPI vulkan +set r_staticVerify 1
echo "final3 done"
