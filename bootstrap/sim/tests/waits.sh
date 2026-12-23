#!/bin/sh
# waits.sh GEM5 OUT: every kernel of waits.c on the three cores.
# Build waits first: cc -O2 -static -nostdlib -ffreestanding
#   -fno-tree-loop-distribute-patterns -o waits waits.c (an Arm64 compiler).
gem5=$1; out=$2
here=$(cd "$(dirname "$0")" && pwd)
for kind in l1 l2 memory divide multiply branch forward fetch queue; do
    sh "$here/../stalls.sh" "$gem5" "$out/$kind" 1 "$here/waits" $kind simulated &
done
wait
