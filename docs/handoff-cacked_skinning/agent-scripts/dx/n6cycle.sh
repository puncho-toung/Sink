#!/bin/bash
# n6cycle.sh : the check of N-6. Release alone, then Debug writing the blobs, then Release again; the blob folder compared each time.
cd "D:/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7/dx"
PY="D:/NecroGame/claudespace/TOOLS/python/python.exe"
RP="D:/NecroGame/claudespace/rbdoom-u7-dx/base/renderprogs2"
wipe() { rm -rf "$RP/dxil_rz" "$RP/spirv_rz" "$RP/dev"; }
echo "== step 0: the folder as the old script's Release builds left it is kept as n6/R0" 
rm -rf n6/R0 && cp -r "$RP" n6/R0
echo "== step 1: blobs deleted, Release build with the new script"
wipe
$PY ../tools/build.py dx > n6/build_release1.out 2>&1; tail -2 n6/build_release1.out
$PY cmpdir.py n6/R0 "$RP" > n6/cmp_release1_vs_R0.txt; tail -4 n6/cmp_release1_vs_R0.txt
rm -rf n6/R1 && cp -r "$RP" n6/R1
echo "== step 2: blobs deleted, Debug build writes them"
wipe
$PY ../tools/build.py dx --config Debug > n6/build_debug.out 2>&1; tail -2 n6/build_debug.out
$PY cmpdir.py n6/R1 "$RP" > n6/cmp_debug_vs_R1.txt; tail -4 n6/cmp_debug_vs_R1.txt
echo "== step 3: Release build after the Debug build"
$PY ../tools/build.py dx > n6/build_release2.out 2>&1; tail -2 n6/build_release2.out
$PY cmpdir.py n6/R1 "$RP" > n6/cmp_release2_vs_R1.txt; tail -4 n6/cmp_release2_vs_R1.txt
echo "n6cycle done"
