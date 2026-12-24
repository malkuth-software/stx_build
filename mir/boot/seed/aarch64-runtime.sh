#!/usr/bin/env bash
# MIR.Boot seed: build compiler-rt for AArch64 Linux into the seed (mir/boot/SEED.md).
#
# Run by the integrator on the build host as the yard's user, inside slot,
# after install.sh has installed, locked and closed the seed:
#   ~/mir/bin/slot -- bash mir/boot/seed/aarch64-runtime.sh [--twice] [--seed DIR] [--source DIR] [--build DIR]
#
# 1. Copies the llvm-project 23.1.7 runtimes source, by content, into
#    src/llvm-runtimes-23.1.7/ of the seed, so that the runtime is rebuilt from
#    the seed alone.
# 2. Configures compiler-rt through the runtimes/ entry point for
#    aarch64-unknown-linux-gnu with the seed's wrappers and AArch64 sysroot:
#    builtins, crtbegin/crtend, and the address and undefined-behaviour
#    sanitizers; every other part off.
# 3. Builds and installs it into a stage in the build directory, outside the
#    seed, with ninja -j "$MIR_JOBS".
# 4. Installs exactly the driver's files into
#    llvm/lib/clang/23/lib/aarch64-unknown-linux-gnu/, replacing that directory.
# 5. With --twice, builds again into an empty build directory and requires
#    every installed file to be byte-identical to the second build's.
# 6. Rewrites seed.lock with lock.sh, makes the whole seed read-only again,
#    and removes the build directory.
# The seed stays read-only except where a step writes: the seed directory
# itself and src/ while the source is copied and the lock rewritten, the
# resource directory's lib/ while the runtime is installed.
# Prints each step and a summary of the installed files with their SHA-256.
# A failure exits 1 naming its cause and what it left: the build directory is
# kept for inspection, and a seed left writable is named.
set -euo pipefail
shopt -s inherit_errexit
umask 022

seed_root=/home/fable/mir/seed
source_origin=/home/fable/crossgal/llvm-src
build_root=""
twice=no
here=$(cd "$(dirname "$0")" && pwd -P)

readonly triple=aarch64-unknown-linux-gnu
readonly source_name=llvm-runtimes-23.1.7
# The files the driver looks for in the per-target directory, in the order the
# summary lists them; each gets its .syms companion when the x86-64 directory
# has one for its counterpart.
readonly driver_names=(
    libclang_rt.builtins.a
    clang_rt.crtbegin.o
    clang_rt.crtend.o
    libclang_rt.asan.a
    libclang_rt.asan_cxx.a
    libclang_rt.asan_static.a
    libclang_rt.ubsan_standalone.a
    libclang_rt.ubsan_standalone_cxx.a
)

seed_opened=no

fail() {
    printf 'aarch64-runtime.sh: %s\n' "$*" >&2
    if [ "$seed_opened" = yes ]; then
        printf 'aarch64-runtime.sh: the seed at %s is left partly writable and its seed.lock may be stale; rerun, or chmod -R a-w it\n' "$seed_root" >&2
    fi
    exit 1
}
step() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case $1 in
        --twice) twice=yes; shift ;;
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        --source) [ $# -ge 2 ] || fail "--source needs a directory"; source_origin=$2; shift 2 ;;
        --build) [ $# -ge 2 ] || fail "--build needs a directory"; build_root=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
case $seed_root in /?*) ;; *) fail "the seed directory must be absolute: $seed_root" ;; esac
case $seed_root in */) fail "the seed directory must not end in /: $seed_root" ;; esac
[ -n "$build_root" ] || build_root=$(dirname -- "$seed_root")/seed-build/aarch64-runtime
case $build_root in /?*/?*) ;; *) fail "the build directory must be absolute and below a folder: $build_root" ;; esac
case $build_root in "$seed_root"|"$seed_root"/*) fail "the build directory must lie outside the seed: $build_root" ;; esac
[ "$(id -u)" -ne 0 ] || fail "run as the yard's user, not as root"

# ---------------------------------------------------------------------------
# Everything that can be refused is refused before anything is written.

case ${MIR_JOBS:-} in
    '' | *[!0-9]* | 0) fail "MIR_JOBS is '${MIR_JOBS:-}'; run inside ~/mir/bin/slot; nothing written" ;;
esac
for tool in cmake ninja rsync python3 sha256sum realpath diff cmp install; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool; nothing written"
done
python=$(command -v python3)
ninja_program=$(command -v ninja)
[ -f "$seed_root/seed.lock" ] || fail "no seed.lock in $seed_root; run install.sh first; nothing written"
[ -f "$here/lock.sh" ] || fail "lock.sh is not beside aarch64-runtime.sh; nothing written"
for name in clang clang++ ld.lld llvm-ar llvm-ranlib llvm-nm llvm-objcopy llvm-objdump llvm-readelf; do
    [ -x "$seed_root/bin/$name" ] || fail "missing the wrapper $seed_root/bin/$name; nothing written"
done
sysroot=$seed_root/sysroots/linux-arm64
cxx_runtime=$seed_root/runtimes/linux-arm64
resource_lib=$seed_root/llvm/lib/clang/23/lib
x64_dir=$resource_lib/x86_64-unknown-linux-gnu
a64_dir=$resource_lib/$triple
[ -f "$sysroot/usr/lib/gcc/aarch64-linux-gnu/13/libgcc.a" ] || fail "no AArch64 sysroot at $sysroot; nothing written"
[ -f "$cxx_runtime/lib/libc++.a" ] || fail "no AArch64 C++ runtime at $cxx_runtime; nothing written"
[ -d "$x64_dir" ] || fail "no x86-64 compiler-rt at $x64_dir to name the .syms files by; nothing written"

[ -f "$source_origin/runtimes/CMakeLists.txt" ] || fail "no runtimes/CMakeLists.txt under $source_origin; nothing written"
[ -d "$source_origin/compiler-rt" ] || fail "no compiler-rt/ under $source_origin; nothing written"
version_file=$source_origin/cmake/Modules/LLVMVersion.cmake
[ -f "$version_file" ] || fail "no $version_file; nothing written"
for part in 'MAJOR 23' 'MINOR 1' 'PATCH 7'; do
    grep -Eq "set\\(LLVM_VERSION_${part% *}[[:space:]]+${part#* }\\)" -- "$version_file" \
        || fail "$version_file does not set LLVM_VERSION_${part% *} ${part#* }; nothing written"
done

installed_names=()
for name in "${driver_names[@]}"; do
    installed_names+=("$name")
    if [ -f "$x64_dir/$name.syms" ]; then
        installed_names+=("$name.syms")
    fi
done

# ---------------------------------------------------------------------------
# 1. The source, by content. The seed directory is opened so that src/ can be
# made in it and seed.lock replaced at the end.

source_copy=$seed_root/src/$source_name
step "copying $source_origin to $source_copy by content"
seed_opened=yes
chmod u+w -- "$seed_root" || fail "cannot make $seed_root writable"
if [ -d "$seed_root/src" ]; then
    chmod -R u+w -- "$seed_root/src" || fail "cannot make $seed_root/src writable"
fi
mkdir -p -- "$source_copy"
rsync -rlpc --delete "$source_origin/" "$source_copy/" \
    || fail "rsync of $source_origin failed; $source_copy is partly updated"
diff -r --no-dereference -q -- "$source_origin" "$source_copy" > /dev/null \
    || fail "the copy of $source_origin differs from its source"
copy_real=$(realpath -e -- "$source_copy")
while IFS= read -r -d '' link; do
    resolved=$(realpath -m -- "$link")
    case $resolved in
        "$copy_real"|"$copy_real"/*) ;;
        *) fail "symbolic link resolves outside the source copy: $link -> $resolved" ;;
    esac
done < <(find "$source_copy" -type l -print0)
chmod -R a-w -- "$seed_root/src"

# ---------------------------------------------------------------------------
# 2-3. Configure, build and stage. The source and build directories are
# mapped to fixed names in every embedded path, the wrappers pass no
# environment to the tools, and -Werror=date-time refuses any time-dependent
# macro, so the staged files depend only on the seed. Link words go only into
# the linker flags, because a link option in a -c command is an unused
# argument. Configure-time links take the sysroot's libgcc.a, since no AArch64
# compiler-rt exists before this build, and any C++ link resolves the C++
# library to the seed's libc++, never to the sysroot's libstdc++. The
# sanitizer runtimes themselves are compiled with -nostdinc++ by compiler-rt
# and link no C++ library (SANITIZER_CXX_ABI=none): the C++ ABI references of
# ubsan's type checks are resolved at a program's link by link-cxx's
# libc++abi.

build_runtime() {
    local build=$build_root/build stage=$build_root/stage
    local compile_words link_words name found count
    compile_words="-ffile-prefix-map=$source_copy=/$source_name -ffile-prefix-map=$build_root=/aarch64-runtime -Wdate-time -Werror=date-time"
    link_words="-fuse-ld=lld --rtlib=libgcc --unwindlib=none -L$cxx_runtime/lib -Wl,--build-id=none"

    rm -rf -- "$build_root"
    mkdir -p -- "$build" "$stage" "$build_root/collect"
    step "configuring compiler-rt for $triple in $build"
    cmake -G Ninja -S "$source_copy/runtimes" -B "$build" \
        -DCMAKE_MAKE_PROGRAM="$ninja_program" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$stage" \
        -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
        -DCMAKE_SYSROOT="$sysroot" \
        -DCMAKE_C_COMPILER="$seed_root/bin/clang" \
        -DCMAKE_CXX_COMPILER="$seed_root/bin/clang++" \
        -DCMAKE_ASM_COMPILER="$seed_root/bin/clang" \
        -DCMAKE_C_COMPILER_TARGET="$triple" \
        -DCMAKE_CXX_COMPILER_TARGET="$triple" \
        -DCMAKE_ASM_COMPILER_TARGET="$triple" \
        -DCMAKE_AR="$seed_root/bin/llvm-ar" \
        -DCMAKE_RANLIB="$seed_root/bin/llvm-ranlib" \
        -DCMAKE_NM="$seed_root/bin/llvm-nm" \
        -DCMAKE_OBJCOPY="$seed_root/bin/llvm-objcopy" \
        -DCMAKE_OBJDUMP="$seed_root/bin/llvm-objdump" \
        -DCMAKE_READELF="$seed_root/bin/llvm-readelf" \
        -DCMAKE_LINKER="$seed_root/bin/ld.lld" \
        -DCMAKE_C_FLAGS="$compile_words" \
        -DCMAKE_CXX_FLAGS="$compile_words -stdlib=libc++" \
        -DCMAKE_ASM_FLAGS="$compile_words" \
        -DCMAKE_EXE_LINKER_FLAGS="$link_words" \
        -DCMAKE_SHARED_LINKER_FLAGS="$link_words" \
        -DCMAKE_MODULE_LINKER_FLAGS="$link_words" \
        -DPython3_EXECUTABLE="$python" \
        -DLLVM_ENABLE_RUNTIMES=compiler-rt \
        -DLLVM_DEFAULT_TARGET_TRIPLE="$triple" \
        -DLLVM_ENABLE_PER_TARGET_RUNTIME_DIR=ON \
        -DLLVM_INCLUDE_TESTS=OFF \
        -DLLVM_INCLUDE_DOCS=OFF \
        -DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON \
        -DCOMPILER_RT_INCLUDE_TESTS=OFF \
        -DCOMPILER_RT_BUILD_BUILTINS=ON \
        -DCOMPILER_RT_BUILD_CRT=ON \
        -DCOMPILER_RT_BUILD_SANITIZERS=ON \
        -DCOMPILER_RT_SANITIZERS_TO_BUILD='asan;ubsan_minimal' \
        -DCOMPILER_RT_BUILD_XRAY=OFF \
        -DCOMPILER_RT_BUILD_LIBFUZZER=OFF \
        -DCOMPILER_RT_BUILD_PROFILE=OFF \
        -DCOMPILER_RT_BUILD_MEMPROF=OFF \
        -DCOMPILER_RT_BUILD_ORC=OFF \
        -DCOMPILER_RT_BUILD_CTX_PROFILE=OFF \
        -DCOMPILER_RT_BUILD_GWP_ASAN=OFF \
        -DCOMPILER_RT_USE_BUILTINS_LIBRARY=OFF \
        -DSANITIZER_CXX_ABI=none \
        || fail "configuring compiler-rt failed; $build_root is left"
    step "building compiler-rt with ninja -j $MIR_JOBS"
    # Only the static runtimes the driver links are built and installed:
    # compiler-rt always adds the shared sanitizer libraries as well, and those
    # cannot link with no C++ ABI library (SANITIZER_CXX_ABI=none), so the
    # aggregate install target is not used. Each runtime is its own ninja
    # target and its own install component.
    local targets=(clang_rt.builtins-aarch64 clang_rt.crtbegin-aarch64 clang_rt.crtend-aarch64
        clang_rt.asan-aarch64 clang_rt.asan-aarch64-symbols clang_rt.asan_cxx-aarch64
        clang_rt.asan_cxx-aarch64-symbols clang_rt.asan_static-aarch64
        clang_rt.ubsan_standalone-aarch64 clang_rt.ubsan_standalone-aarch64-symbols
        clang_rt.ubsan_standalone_cxx-aarch64 clang_rt.ubsan_standalone_cxx-aarch64-symbols)
    local component
    ninja -C "$build" -j "$MIR_JOBS" "${targets[@]}" || fail "building compiler-rt failed; $build_root is left"
    for component in "${targets[@]}"; do
        case $component in *-symbols) continue ;; esac
        cmake --install "$build" --component "$component" > /dev/null \
            || fail "installing the component $component failed; $build_root is left"
    done
    # The export lists (.syms) belong to CMake's Unspecified component, which
    # also carries files the driver does not use; take them from the build tree.
    local syms
    for syms in "$build"/compiler-rt/lib/aarch64-unknown-linux-gnu/*.a.syms; do
        [ -f "$syms" ] || fail "the build made no .syms files; $build_root is left"
        install -m 0644 -- "$syms" "$stage/lib/aarch64-unknown-linux-gnu/" \
            || fail "cannot stage $syms; $build_root is left"
    done

    # Collect exactly the driver's files from wherever the install put them.
    for name in "${installed_names[@]}"; do
        found=$(find "$stage" -type f -name "$name" -print)
        count=$(printf '%s' "$found" | grep -c '^' || true)
        [ "$count" -eq 1 ] \
            || fail "the stage holds $count files named $name (it holds: $(find "$stage" -type f -printf '%P ' | head -c 2000)); $build_root is left"
        cp -- "$found" "$build_root/collect/$name"
    done
}

build_runtime

# ---------------------------------------------------------------------------
# 4. Install. The per-target directory is replaced as a whole, so it holds
# exactly the driver's files; lib/ is writable for this step only.

step "installing into $a64_dir"
fresh_dir=$resource_lib/.$triple.new
chmod u+w -- "$resource_lib" || fail "cannot make $resource_lib writable"
for old in "$fresh_dir" "$a64_dir"; do
    if [ -e "$old" ]; then
        chmod -R u+w -- "$old"
        rm -rf -- "$old"
    fi
done
mkdir -- "$fresh_dir"
for name in "${installed_names[@]}"; do
    install -m 0644 -- "$build_root/collect/$name" "$fresh_dir/$name" || fail "cannot copy $name into $fresh_dir"
done
mv -- "$fresh_dir" "$a64_dir" || fail "cannot rename $fresh_dir to $a64_dir; the AArch64 runtime is absent"
chmod -R a-w -- "$a64_dir"
chmod a-w -- "$resource_lib"

# ---------------------------------------------------------------------------
# 5. Reproducibility.

if [ "$twice" = yes ]; then
    step "building again into an empty build directory"
    build_runtime
    for name in "${installed_names[@]}"; do
        cmp -s -- "$build_root/collect/$name" "$a64_dir/$name" \
            || fail "the second build's $name differs from the installed one; $build_root is left"
    done
    printf '   both builds gave identical bytes for all %s files\n' "${#installed_names[@]}"
fi

rm -rf -- "$build_root"

# ---------------------------------------------------------------------------
# 6. Lock and close the seed.

step "rewriting $seed_root/seed.lock"
bash "$here/lock.sh" --seed "$seed_root" > "$seed_root/seed.lock.part" \
    || fail "lock.sh failed; $seed_root/seed.lock.part is left and seed.lock is stale"
mv -f -- "$seed_root/seed.lock.part" "$seed_root/seed.lock"
chmod -R a-w -- "$seed_root"
seed_opened=no

step "installed into $a64_dir"
for name in "${installed_names[@]}"; do
    digest=$(sha256sum < "$a64_dir/$name")
    printf '   %s %s\n' "${digest%% *}" "$name"
done
grep -E '^(source|link aarch64-linux|gap aarch64-linux|identity) ' "$seed_root/seed.lock" | sed 's/^/   /' || true
step "commit $seed_root/seed.lock as mir/boot/seed.lock"
