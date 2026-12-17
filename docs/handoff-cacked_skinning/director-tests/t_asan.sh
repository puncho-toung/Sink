#!/bin/bash
# t_asan.sh LABEL:MAP:CFG[:TIMEOUT] ... : each run of the AddressSanitizer build with its own report file logs/asan-LABEL.txt
P7=/d/NecroGame/claudespace/plans/merged-build-review-2026-12-15/phase7
export PATH="/c/Programs/Microsoft Visual Studio/2022/Enterprise/VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64:$PATH"
export ASAN_OPTIONS="continue_on_error=1"
cd $P7
for spec in "$@"; do
  IFS=: read label map cfg tmo <<< "$spec"
  export COE_LOG_FILE="D:\\NecroGame\\claudespace\\plans\\merged-build-review-2026-12-15\\phase7\\logs\\asan-$label.txt"
  rm -f logs/asan-$label.txt
  D:/NecroGame/claudespace/TOOLS/python/python.exe tools/rigrun.py main asan-$label $map $cfg --exe D:/NecroGame/claudespace/rbdoom-unified/build-asan/Release/RBDoom3BFG.exe --timeout ${tmo:-1200} | cut -c1-60
  if [ -f logs/asan-$label.txt ]; then
    echo "  reports: $(grep -c SUMMARY logs/asan-$label.txt); outside the passes' binding lists:"
    grep SUMMARY logs/asan-$label.txt | sed 's/==[0-9]*==//' | grep -v "stack-use-after-scope.*\\\\Passes\\\\" | sort | uniq -c | sort -rn | cut -c1-230 | head -12
  else echo "  no report file"; fi
  echo "  $(grep -o 'clipTraceTest: digest 0x[0-9a-f]*\|set digest 0x[0-9a-f]*, order digest 0x[0-9a-f]*\|sectorVerify: [0-9]* checks, [0-9]* diffs' logs/run-main-asan-$label.log | sort | uniq -c | tr '\n' ';' | cut -c1-300)"
done
