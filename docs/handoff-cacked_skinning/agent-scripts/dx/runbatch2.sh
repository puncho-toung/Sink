#!/bin/bash
# one game of mine at a time: the runs share one save folder
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
E=../bin/dx-09.exe
$PY dxrig.py p1-statesA-09 alphalabs4 dx_p1_statesA.cfg --exe $E --timeout 300 --quiet +set r_swapInterval 1 2>&1 | tail -2
$PY dxrig.py p1-statesB-09 alphalabs4 dx_p1_statesB.cfg --exe $E --timeout 300 --quiet +set r_swapInterval 1 2>&1 | tail -2
$PY dxrig.py p1-late2-09 alphalabs4 dx_p1_late2.cfg --exe $E --timeout 300 --quiet +set r_swapInterval 1 2>&1 | tail -2
$PY ../tools/rigrun.py dx p3-remove-09 alphalabs4 dx_p3_remove.cfg --exe $E --timeout 120 2>&1 | tail -1
echo batch2 done
