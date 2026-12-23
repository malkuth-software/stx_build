#!/bin/zsh
# instrument.sh WORK LAB TOOLS : configure and build clang from LAB's stock source and
# compiler with every function's entry and exit reported to calls.cpp. Run under guard.py.
#   WORK  folder for the tree (WORK/itree) and the recorder (WORK/calls.o)
#   LAB   the folder that holds secondsrc/llvm and baseline/bin/clang++
#   TOOLS this folder (bootstrap/layout)
set -e
W=$1; L=$2; T=$3
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
CXX=$L/baseline/bin/clang++; CC=$L/baseline/bin/clang
$CXX -O2 -std=c++20 -arch arm64 -c $T/calls.cpp -o $W/calls.o
mkdir -p $W/itree; cd $W/itree
cmake -G Ninja $L/secondsrc/llvm \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=$CC -DCMAKE_CXX_COMPILER=$CXX \
  -DLLVM_ENABLE_PROJECTS='clang;lld' -DLLVM_TARGETS_TO_BUILD='AArch64;X86' \
  -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF \
  -DLLVM_CCACHE_BUILD=OFF \
  -DCMAKE_C_FLAGS=-finstrument-functions-after-inlining \
  -DCMAKE_CXX_FLAGS=-finstrument-functions-after-inlining \
  -DCMAKE_EXE_LINKER_FLAGS=$W/calls.o > $W/logs/icfg.log 2>&1
ninja -j 4 clang > $W/logs/ibuild.log 2>&1
