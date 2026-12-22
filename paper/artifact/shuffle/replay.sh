#!/bin/sh
# Run from paper/artifact/shuffle on a build worker. Supply a fresh output
# directory. Failed steps leave their partial evidence there for inspection.
set -eu
test "$#" -eq 1 || { echo "usage: sh replay.sh NEW_DIRECTORY" >&2; exit 2; }
export LC_ALL=C
ulimit -c 0
mkdir "$1"
cp input/scene.cpp input/scene.hpp input/scene.flow tools/check.cpp tools/expand.py tools/project.py "$1/"
cd "$1"
case "$(uname -m)" in
  x86_64) arch=x86_64 ;;
  arm64|aarch64) arch=arm64 ;;
  *) echo "This case covers AArch64 and x86-64" >&2; exit 1 ;;
esac
clang++ --version > versions.txt
llc --version >> versions.txt
clang++ -O3 -std=c++20 -fno-discard-value-names -c -emit-llvm scene.cpp -o prod.bc
llvm-dis prod.bc -o prod.ll
clang++ -O3 -std=c++20 -c scene.cpp -o prod.o
clang++ -O3 -std=c++20 -c scene.cpp -o traced.o \
  -mllvm -filter-print-funcs=shuffleboard_score -mllvm -print-before-all -mllvm -print-after-all 2>passes.txt
cmp prod.o traced.o
sed -n '/^# .*Before Machine Instruction Scheduler/,/^# End machine code/p' passes.txt > stage-before.txt
sed -n '/^# .*After Machine Instruction Scheduler/,/^# End machine code/p' passes.txt > stage-after.txt
test -s stage-before.txt && test -s stage-after.txt || exit 1
clang++ -O3 -std=c++20 -c scene.cpp -o off.o -mllvm -enable-misched=false \
  -mllvm -filter-print-funcs=shuffleboard_score -mllvm -print-before=machine-scheduler \
  -mllvm -print-after=machine-scheduler 2>off.txt

llc -O3 -stop-before=machine-scheduler prod.bc -o before.mir
llc -O3 -stop-after=machine-scheduler prod.bc -o after.mir
llc -O3 -run-pass=machine-scheduler -verify-machineinstrs before.mir -o isolated.mir
llc -O3 -run-pass=machine-scheduler -enable-misched=false -verify-machineinstrs before.mir -o control.mir
for tag in before after isolated control; do
    sed -n '/^body:/,$p' "$tag.mir" > "$tag.body"
    test -s "$tag.body"
done
cmp after.body isolated.body
cmp before.body control.body
llvm-objdump -d --no-show-raw-insn prod.o > actual.lst
llvm-objdump -d --no-show-raw-insn off.o > off.lst

# Expand only the known folded operations. This adapter is specific to the
# two recorded LLVM lowerings. It fails if a new compiler changes the shape.
python3 -B expand.py
llc -O3 -run-pass=machine-scheduler -verify-machineinstrs fixed.mir -o fixed-after.mir
for tag in before isolated fixed fixed-after; do
    case "$tag" in
        before|fixed) point=before ;;
        *) point=after ;;
    esac
    llc -O3 "-start-$point=machine-scheduler" -verify-machineinstrs -filetype=obj "$tag.mir" -o "$tag.o"
    llvm-objdump -d --no-show-raw-insn "$tag.o" > "$tag.lst"
    tail -n +4 "$tag.lst" > "$tag.dis"
done
tail -n +4 actual.lst > prod.dis
cmp prod.dis before.dis
cmp prod.dis isolated.dis
cmp fixed.dis fixed-after.dis

python3 -B project.py
for which in scene scheduled; do
    stx-priroda encode "$arch" "$which.flow" "$which.dna"
    stx-priroda inspect "$which.dna" > "$which.json"
    stx-priroda ticker "$which.dna" 0 > "$which.csv"
done
cat scene.json scheduled.json
clang++ -std=c++20 -O2 -pedantic -Wall -Wextra -Wconversion -Werror -c check.cpp -o check.o
for tag in prod off isolated fixed-after; do
    clang++ check.o "$tag.o" -o "check-$tag"
    printf '%s ' "$tag"
    "./check-$tag"
done > checked.txt
cat checked.txt
stx-dispatch "$arch" scene.flow > dispatch.json
cat dispatch.json
for mode in topdown bottomup; do
    clang++ -O3 -std=c++20 -c scene.cpp -o "$mode.o" -mllvm "-misched-prera-direction=$mode" \
      -mllvm -filter-print-funcs=shuffleboard_score -mllvm -print-before=machine-scheduler \
      -mllvm -print-after=machine-scheduler 2>"$mode.txt"
    llvm-objdump -d --no-show-raw-insn "$mode.o" > "$mode.lst"
    clang++ check.o "$mode.o" -o "check-$mode"
    "./check-$mode" > "$mode-check.txt"
done
