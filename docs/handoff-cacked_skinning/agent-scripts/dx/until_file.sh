#!/bin/bash
# until_file.sh FILE TEXT [SECONDS] : waits until FILE holds TEXT (at most SECONDS, default 110)
n=${3:-110}
for i in $(seq 1 $n); do
  if grep -q "$2" "$1" 2>/dev/null; then echo "found after $i s"; exit 0; fi
  sleep 1
done
echo "not yet after $n s"
