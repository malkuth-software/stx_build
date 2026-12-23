#!/bin/sh
# stalls.sh GEM5 OUT MARK PROGRAM ARGS...
# The stall trace of one stretch, from MARK to the next, on all three cores:
# in order first, since the out-of-order traces take its register lists. The
# two out-of-order runs go in parallel; every simulation waits for the shared
# job limit (SLOT_DIR). Ends with the side-by-side comparison.
# For the workload: stalls.sh GEM5 OUT 2 VERSIONS/stock/program simulated INPUT 20
# (mark 2 opens the lexer; 3 parse, 4 emit, 6 optimize, 8 generate).
set -e
gem5=$1; out=$2; mark=$3; shift 3
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
sh "$here/trace.sh" "$gem5" "$out/inorder" inorder "$mark" "$out/registers.json" "$@"
for core in ooo2 ooo8; do sh "$here/trace.sh" "$gem5" "$out/$core" $core "$mark" "$out/registers.json" "$@" & done
wait
python3 -B "$here/compare_stalls.py" inorder="$out/inorder/stalls.json" ooo2="$out/ooo2/stalls.json" ooo8="$out/ooo8/stalls.json" > "$out/compare.txt"
