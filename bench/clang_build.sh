#!/bin/sh
# Release configuration for the isolated apple-arm64 compiler comparison.
# Pass the same LLVM release, bootstrap compiler and SDK to both builds.
set -eu
source_root=${1:?LLVM source root}
bootstrap=${2:?bootstrap bin directory}
build=${3:?fresh output path}
jobs=${4:?concurrency limit}
overlay=${5:-}
case "$jobs" in [1-4]) ;; *) echo 'Use one through four jobs.' >&2;exit 2;; esac
source_root=$(cd "$source_root" && pwd)
bootstrap=$(cd "$bootstrap" && pwd)
export CC="$bootstrap/clang" CXX="$bootstrap/clang++"
test -x "$CXX"
flags='-O3 -DNDEBUG'
if test -n "$overlay"; then
    test -f "$overlay"
    case "$overlay" in /*) ;; *) echo 'Use an absolute overlay path.' >&2;exit 2;; esac
    flags="$flags -ivfsoverlay \"$overlay\""
fi
mkdir "$build"
build=$(cd "$build" && pwd)
cmake -G Ninja -S "$source_root/llvm" -B "$build" -DCMAKE_BUILD_TYPE=Release \
  '-DLLVM_ENABLE_PROJECTS=clang;lld' '-DLLVM_TARGETS_TO_BUILD=AArch64;X86' \
  "-DCMAKE_CXX_FLAGS_RELEASE=$flags" '-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG' \
  -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF \
  -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_ZLIB=OFF \
  -DLLVM_PARALLEL_LINK_JOBS=1 -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DLLVM_ENABLE_WERROR=OFF -DCLANG_ENABLE_STATIC_ANALYZER=ON -DLLVM_ENABLE_BINDINGS=OFF \
  -DLLVM_CCACHE_BUILD=OFF > "$build/configure.log" 2>&1
ninja -C "$build" -j "$jobs" clang clang-resource-headers > "$build/build.log" 2>&1
"$build/bin/clang-23" --version
