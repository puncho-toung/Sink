#!/bin/bash
# until_done.sh FILE PATTERN [SECONDS]: waits until FILE holds PATTERN
n=0; max=${3:-900}
until grep -q "$2" "$1" 2>/dev/null; do sleep 5; n=$((n+5)); [ $n -ge $max ] && { echo "timed out"; exit 1; }; done
echo found
