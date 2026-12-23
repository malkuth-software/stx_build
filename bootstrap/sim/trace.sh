#!/bin/sh
# trace.sh GEM5 OUT CORE MARK REGISTERS PROGRAM ARGS...
# One simulation with its stall trace from MARK to the next mark, read as it
# is written through a pipe; only the aggregates in OUT/stalls.json remain.
# On the in-order core REGISTERS is written, on the others it is read: O3's
# trace does not name registers, so they come from an in-order run first.
set -e
gem5=$1; out=$2; core=$3; mark=$4; registers=$5; shift 5
here=$(cd "$(dirname "$0")" && pwd)
rm -rf "$out"; mkdir -p "$out"; mkfifo "$out/trace"
if [ "$core" = inorder ]; then
    flags=Exec,MinorTrace; kind=minor; keep='MinorInst|: T0 : |branch=[A-Z]|havePC='; regs="--save-registers $registers"
else
    flags=Exec,O3PipeView; kind=o3; keep='^O3PipeView|: T0 : '; regs="--registers $registers"
fi
nice -n 15 grep -E "$keep" < "$out/trace" |
    nice -n 15 python3 -B "$here/stalls.py" $kind --marks "$out/simout.txt" --mark "$mark" $regs --out "$out/stalls.json" > "$out/stalls.txt" &
nice -n 15 python3 -B "$here/slot.py" "$gem5" -r -e --debug-file=trace -d "$out" "$here/machine.py" --trace "$mark" --flags $flags "$core" "$@" || echo "gem5 failed: $?" >> "$out/stalls.txt"
wait
rm -f "$out/trace"
