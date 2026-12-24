#!/usr/bin/env bash
# MIR.Boot seed: build the compiler runtimes the owner's toolchain lacks into
# the seed (mir/boot/SEED.md): compiler-rt for AArch64 Linux, and compiler-rt's
# builtins for macOS and Windows on both architectures.
#
# Run by the integrator on the build host as the yard's user, inside slot,
# after install.sh has installed, locked and closed the seed:
#   ~/mir/bin/slot -- bash mir/boot/seed/runtimes.sh --stxlib DIR [--stxlib-commit C] [--twice] [--seed DIR] [--source DIR] [--build DIR]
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
# 6. Builds compiler-rt's builtins, and only the builtins, for
#    x86_64-apple-macos13, aarch64-apple-macos13, x86_64-pc-windows-msvc and
#    aarch64-pc-windows-msvc, freestanding and with no SDK, by compiling the
#    fixed source lists below directly with the seed and archiving them with
#    the seed's llvm-ar (Mach-O: darwin format; COFF: coff format). Each is
#    built twice into empty directories and must be byte-identical. Each is
#    installed where the driver looks for it, as -print-libgcc-file-name
#    --rtlib=compiler-rt names it, except that each macOS architecture gets
#    its own archive beside the universal one the driver names, and replaces
#    the directory below lib/ that holds it.
# 7. Writes the macOS and Windows link inputs from STXlib's repository DIR at
#    commit C: libsystem.sh the text-based stubs of libSystem under macos/,
#    implibs.sh the import libraries under windows/.
# 8. Rewrites seed.lock with lock.sh, once, makes the whole seed read-only
#    again, and removes the build directory.
# The seed stays read-only except where a step writes: the seed directory
# itself and src/ while the source is copied, the link inputs written and the
# lock rewritten, the resource directory's lib/ while the runtime is
# installed.
# Prints each step and a summary of the installed files with their SHA-256.
# A failure exits 1 naming its cause and what it left: the build directory is
# kept for inspection, and a seed left writable is named.
set -euo pipefail
shopt -s inherit_errexit
umask 022

seed_root=/home/fable/mir/seed
stxlib=""
stxlib_commit=0b2c5d509663c618682bf92ae175ec827aecf1ff
source_origin=/home/fable/crossgal/llvm-src
build_root=""
twice=no
here=$(cd "$(dirname "$0")" && pwd -P)

readonly a64_triple=aarch64-unknown-linux-gnu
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
    printf 'runtimes.sh: %s\n' "$*" >&2
    if [ "$seed_opened" = yes ]; then
        printf 'runtimes.sh: the seed at %s is left partly writable and its seed.lock may be stale; rerun, or chmod -R a-w it\n' "$seed_root" >&2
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
        --stxlib) [ $# -ge 2 ] || fail "--stxlib needs a directory"; stxlib=$2; shift 2 ;;
        --stxlib-commit) [ $# -ge 2 ] || fail "--stxlib-commit needs a commit"; stxlib_commit=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
case $seed_root in /?*) ;; *) fail "the seed directory must be absolute: $seed_root" ;; esac
case $seed_root in */) fail "the seed directory must not end in /: $seed_root" ;; esac
[ -n "$build_root" ] || build_root=$(dirname -- "$seed_root")/seed-build/runtimes
case $build_root in /?*/?*) ;; *) fail "the build directory must be absolute and below a folder: $build_root" ;; esac
case $build_root in "$seed_root"|"$seed_root"/*) fail "the build directory must lie outside the seed: $build_root" ;; esac
[ "$(id -u)" -ne 0 ] || fail "run as the yard's user, not as root"
[ -n "$stxlib" ] || fail "--stxlib names the STXlib repository the link inputs are read from; nothing written"
for script in lock.sh libsystem.sh implibs.sh; do
    [ -f "$here/$script" ] || fail "$script is not beside runtimes.sh; nothing written"
done
git -C "$stxlib" rev-parse --verify --quiet "$stxlib_commit^{commit}" > /dev/null \
    || fail "$stxlib has no commit $stxlib_commit; nothing written"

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
[ -f "$here/lock.sh" ] || fail "lock.sh is not beside runtimes.sh; nothing written"
for name in clang clang++ ld.lld llvm-ar llvm-ranlib llvm-nm llvm-objcopy llvm-objdump llvm-readelf; do
    [ -x "$seed_root/bin/$name" ] || fail "missing the launcher $seed_root/bin/$name; nothing written"
done
[ -f "$seed_root/lib/libstdc++.so.6" ] || fail "no seed lib/ in $seed_root; reinstall with install.sh --replace; nothing written"
sysroot=$seed_root/sysroots/linux-arm64
cxx_runtime=$seed_root/runtimes/linux-arm64
resource=$seed_root/llvm/lib/clang/23
resource_lib=$resource/lib
x64_dir=$resource_lib/x86_64-unknown-linux-gnu
a64_dir=$resource_lib/$a64_triple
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

# The builtins sources for the macOS and Windows targets, relative to
# compiler-rt/lib/builtins, from compiler-rt's lib/builtins/CMakeLists.txt:
# its portable C sources less those that need a C library or system headers
# (atomic.c, clear_cache.c, emutls.c, enable_execute_stack.c, eprintf.c,
# gcc_personality_v0.c, int_util.c, os_version_check.c, trampoline_setup.c,
# apple_versioning.c, cpu_model/) and less the assembly overrides, which
# compiler-rt itself omits for the MSVC environment; the portable C forms are
# exact, and one list serves every target. int_util.c's abort hook is
# replaced by mir_abort.c, written below. fp_mode.c is chosen per target.
readonly builtins_generic=(
    absvdi2.c absvsi2.c absvti2.c adddf3.c addsf3.c addvdi3.c addvsi3.c addvti3.c
    ashldi3.c ashlti3.c ashrdi3.c ashrti3.c bswapdi2.c bswapsi2.c clzdi2.c clzsi2.c
    clzti2.c cmpdi2.c cmpti2.c comparedf2.c comparesf2.c ctzdi2.c ctzsi2.c ctzti2.c
    divdc3.c divdf3.c divdi3.c divmoddi4.c divmodsi4.c divmodti4.c divsc3.c divsf3.c
    divsi3.c divti3.c extendhfsf2.c extendsfdf2.c ffsdi2.c ffssi2.c ffsti2.c fixdfdi.c
    fixdfsi.c fixdfti.c fixsfdi.c fixsfsi.c fixsfti.c fixunsdfdi.c fixunsdfsi.c
    fixunsdfti.c fixunssfdi.c fixunssfsi.c fixunssfti.c floatdidf.c floatdisf.c
    floatsidf.c floatsisf.c floattidf.c floattisf.c floatundidf.c floatundisf.c
    floatunsidf.c floatunsisf.c floatuntidf.c floatuntisf.c lshrdi3.c lshrti3.c
    moddi3.c modsi3.c modti3.c muldc3.c muldf3.c muldi3.c mulodi4.c mulosi4.c
    muloti4.c mulsc3.c mulsf3.c multi3.c mulvdi3.c mulvsi3.c mulvti3.c negdf2.c
    negdi2.c negsf2.c negti2.c negvdi2.c negvsi2.c negvti2.c paritydi2.c paritysi2.c
    parityti2.c popcountdi2.c popcountsi2.c popcountti2.c powidf2.c powisf2.c
    subdf3.c subsf3.c subvdi3.c subvsi3.c subvti3.c truncdfhf2.c truncdfsf2.c
    truncsfhf2.c ucmpdi2.c ucmpti2.c udivdi3.c udivmoddi4.c udivmodsi4.c
    udivmodti4.c udivsi3.c udivti3.c umoddi3.c umodsi3.c umodti3.c
)
# Quad precision; each file compiles to nothing where the target has no
# 128-bit float.
readonly builtins_tf=(
    addtf3.c comparetf2.c divtc3.c divtf3.c extenddftf2.c extendhftf2.c extendsftf2.c
    fixtfdi.c fixtfsi.c fixtfti.c fixunstfdi.c fixunstfsi.c fixunstfti.c floatditf.c
    floatsitf.c floattitf.c floatunditf.c floatunsitf.c floatuntitf.c multc3.c multf3.c
    powitf2.c subtf3.c trunctfdf2.c trunctfhf2.c trunctfsf2.c
)
# The x87 80-bit format, for x86-64 macOS only: MSVC's long double is double.
readonly builtins_xf=(
    divxc3.c extendxftf2.c fixunsxfdi.c fixunsxfsi.c fixunsxfti.c fixxfdi.c fixxfti.c
    floatdixf.c floattixf.c floatundixf.c floatuntixf.c mulxc3.c powixf2.c trunctfxf2.c
)
readonly builtins_bf16=(truncdfbf2.c truncsfbf2.c)
readonly builtins_triples=(x86_64-apple-macos13 aarch64-apple-macos13 x86_64-pc-windows-msvc aarch64-pc-windows-msvc)
# Symbols every builtins archive must define: the 128-bit integer helpers.
readonly builtins_required=(__udivti3 __umodti3 __divti3 __modti3 __muloti4 __floattidf __fixdfti)

# The sources of one target, sorted. $1: triple.
builtins_sources() {
    local -a list=("${builtins_generic[@]}" "${builtins_tf[@]}" "${builtins_bf16[@]}")
    case $1 in
        x86_64-apple-*) list+=(i386/fp_mode.c "${builtins_xf[@]}") ;;
        aarch64-*) list+=(aarch64/fp_mode.c) ;;
        x86_64-pc-windows-msvc) list+=(fp_mode.c) ;;
        *) fail "no builtins source list for $1" ;;
    esac
    printf '%s\n' "${list[@]}" | LC_ALL=C sort
}

for triple in "${builtins_triples[@]}"; do
    while IFS= read -r file; do
        [ -f "$source_origin/compiler-rt/lib/builtins/$file" ] \
            || fail "the builtins source list names $file, which compiler-rt/lib/builtins lacks; revise the list; nothing written"
    done < <(builtins_sources "$triple")
done

# Where the driver looks for each target's builtins archive.
declare -A builtins_path
for triple in "${builtins_triples[@]}"; do
    builtins_path[$triple]=$("$seed_root/bin/clang" "--target=$triple" "-resource-dir=$resource" \
        --rtlib=compiler-rt -print-libgcc-file-name) || fail "the driver names no builtins archive for $triple; nothing written"
    case ${builtins_path[$triple]} in
        "$resource_lib"/?*/?*) ;;
        *) fail "the driver names ${builtins_path[$triple]} for $triple, outside $resource_lib; nothing written" ;;
    esac
done
# The driver names one universal archive for both macOS architectures, and the
# seed has no llvm-lipo to make one. MIR's macOS links are -nostdlib and name
# their builtins archive explicitly (the lock's link records), so each
# architecture gets its own archive beside the driver's name instead.
if [ "${builtins_path[x86_64-apple-macos13]}" = "${builtins_path[aarch64-apple-macos13]}" ]; then
    macos_dir=${builtins_path[x86_64-apple-macos13]%/*}
    builtins_path[x86_64-apple-macos13]=$macos_dir/libclang_rt.osx.x86_64.a
    builtins_path[aarch64-apple-macos13]=$macos_dir/libclang_rt.osx.arm64.a
fi
for triple in x86_64-pc-windows-msvc aarch64-pc-windows-msvc; do
    case ${builtins_path[$triple]} in
        "${builtins_path[x86_64-apple-macos13]}"|"${builtins_path[aarch64-apple-macos13]}") fail "$triple shares a builtins archive with macOS; nothing written" ;;
    esac
done
[ "${builtins_path[x86_64-pc-windows-msvc]}" != "${builtins_path[aarch64-pc-windows-msvc]}" ] \
    || fail "both Windows targets take one archive, which COFF cannot hold for two machines; nothing written"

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
    # Every command names the resource directory, and every link the
    # linker's launcher, as the lock's records do. The runtimes use inline atomics, so that a
    # sanitized program never reaches compiler-rt's outline-atomics helpers
    # and their __aarch64_have_lse_atomics constructor (SEED.md).
    compile_words="-resource-dir=$resource -ffile-prefix-map=$source_copy=/$source_name -ffile-prefix-map=$build_root=/aarch64-runtime -Wdate-time -Werror=date-time"
    local c_words="$compile_words -mno-outline-atomics"
    link_words="--ld-path=$seed_root/bin/ld.lld --rtlib=libgcc --unwindlib=none -L$cxx_runtime/lib -Wl,--build-id=none"

    rm -rf -- "$build_root"
    mkdir -p -- "$build" "$stage" "$build_root/collect"
    step "configuring compiler-rt for $a64_triple in $build"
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
        -DCMAKE_C_COMPILER_TARGET="$a64_triple" \
        -DCMAKE_CXX_COMPILER_TARGET="$a64_triple" \
        -DCMAKE_ASM_COMPILER_TARGET="$a64_triple" \
        -DCMAKE_AR="$seed_root/bin/llvm-ar" \
        -DCMAKE_RANLIB="$seed_root/bin/llvm-ranlib" \
        -DCMAKE_NM="$seed_root/bin/llvm-nm" \
        -DCMAKE_OBJCOPY="$seed_root/bin/llvm-objcopy" \
        -DCMAKE_OBJDUMP="$seed_root/bin/llvm-objdump" \
        -DCMAKE_READELF="$seed_root/bin/llvm-readelf" \
        -DCMAKE_LINKER="$seed_root/bin/ld.lld" \
        -DCMAKE_C_FLAGS="$c_words" \
        -DCMAKE_CXX_FLAGS="$c_words -stdlib=libc++" \
        -DCMAKE_ASM_FLAGS="$compile_words" \
        -DCMAKE_EXE_LINKER_FLAGS="$link_words" \
        -DCMAKE_SHARED_LINKER_FLAGS="$link_words" \
        -DCMAKE_MODULE_LINKER_FLAGS="$link_words" \
        -DPython3_EXECUTABLE="$python" \
        -DLLVM_ENABLE_RUNTIMES=compiler-rt \
        -DLLVM_DEFAULT_TARGET_TRIPLE="$a64_triple" \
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
fresh_dir=$resource_lib/.$a64_triple.new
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
# 6. The builtins for macOS and Windows: each source compiled directly by the
# seed, freestanding (the resource directory's headers only, no SDK, no C
# library), with compiler-rt's own build definitions, the source and build
# directories mapped to fixed names, and archived in sorted order with
# llvm-ar's deterministic mode.

# Builds one target's thin archive into $2/<triple>.a. $1: triple; $2: an
# empty directory.
build_builtins() {
    local triple=$1 out=$2 file object format
    local -a words objects=()
    mkdir -p -- "$out/$triple"
    words=("--target=$triple" "-resource-dir=$resource" -std=c11 -O2 -ffreestanding -nostdlibinc -fno-builtin
        -fvisibility=hidden -fomit-frame-pointer -fno-stack-protector -fno-lto -fno-sanitize=all
        -DVISIBILITY_HIDDEN -DCOMPILER_RT_HAS_FLOAT16
        "-ffile-prefix-map=$source_copy=/$source_name" "-ffile-prefix-map=$out=/builtins"
        -Wdate-time -Werror=date-time)
    case $triple in
        *-apple-*) format=darwin ;;
        *-windows-msvc) format=coff; words+=(-mno-incremental-linker-compatible -fms-omit-default-lib) ;;
    esac
    # compiler-rt's int_util.c defines this hook over a C library; the
    # overflow-trapping helpers are its only callers.
    printf '%s\n' \
        '/* MIR.Boot: the abort hook of the trapping builtins, freestanding. */' \
        '__attribute__((noreturn)) void __compilerrt_abort_impl(const char *file, int line, const char *function) {' \
        '    (void)file;' '    (void)line;' '    (void)function;' '    __builtin_trap();' '}' > "$out/mir_abort.c"
    "$seed_root/bin/clang" "${words[@]}" -c "$out/mir_abort.c" -o "$out/$triple/mir_abort.o" \
        || fail "compiling mir_abort.c for $triple; $build_root is left"
    objects+=("$out/$triple/mir_abort.o")
    while IFS= read -r file; do
        object=$out/$triple/${file//\//__}
        object=${object%.c}.o
        "$seed_root/bin/clang" "${words[@]}" -c "$source_copy/compiler-rt/lib/builtins/$file" -o "$object" \
            || fail "compiling $file for $triple; $build_root is left"
        objects+=("$object")
    done < <(builtins_sources "$triple")
    "$seed_root/bin/llvm-ar" "--format=$format" qcsD "$out/$triple.a" "${objects[@]}" \
        || fail "archiving the builtins for $triple; $build_root is left"
    "$seed_root/bin/llvm-nm" -g --defined-only "$out/$triple.a" > "$out/$triple.symbols" \
        || fail "reading the builtins archive for $triple; $build_root is left"
    for symbol in "${builtins_required[@]}"; do
        # Mach-O prefixes C names with one more underscore.
        awk -v a="$symbol" -v b="_$symbol" '$NF == a || $NF == b { found = 1 } END { exit found ? 0 : 1 }' \
            "$out/$triple.symbols" || fail "the builtins for $triple define no $symbol; $build_root is left"
    done
}

# Builds every target into $1 and leaves there the files to install, named
# by their path below the resource directory's lib/ with / as __.
build_all_builtins() {
    local out=$1 triple relative
    rm -rf -- "$out"
    mkdir -p -- "$out/final"
    for triple in "${builtins_triples[@]}"; do
        step "building the builtins for $triple"
        build_builtins "$triple" "$out"
    done
    for triple in "${builtins_triples[@]}"; do
        relative=${builtins_path[$triple]#"$resource_lib"/}
        cp -- "$out/$triple.a" "$out/final/${relative//\//__}"
    done
}

build_all_builtins "$build_root/builtins/first"
if [ "$twice" = yes ]; then
    step "building the builtins again into an empty directory"
    build_all_builtins "$build_root/builtins/second"
    for file in "$build_root/builtins/first/final"/*; do
        cmp -s -- "$file" "$build_root/builtins/second/final/${file##*/}" \
            || fail "the second build's ${file##*/} differs from the first; $build_root is left"
    done
    printf '   both builds gave identical bytes for every builtins archive\n'
fi

# Install: each directory below lib/ that holds a builtins archive is
# replaced as a whole and holds exactly the archives the driver names there.
step "installing the builtins into $resource_lib"
chmod u+w -- "$resource_lib" || fail "cannot make $resource_lib writable"
declare -A builtins_tops
for file in "$build_root/builtins/first/final"/*; do
    relative=${file##*/}
    relative=${relative//__//}
    builtins_tops[${relative%%/*}]=1
done
for top in "${!builtins_tops[@]}"; do
    fresh=$resource_lib/.$top.new
    for old in "$fresh" "$resource_lib/$top"; do
        if [ -e "$old" ]; then
            chmod -R u+w -- "$old"
            rm -rf -- "$old"
        fi
    done
    mkdir -- "$fresh"
    for file in "$build_root/builtins/first/final"/*; do
        relative=${file##*/}
        relative=${relative//__//}
        [ "${relative%%/*}" = "$top" ] || continue
        mkdir -p -- "$(dirname -- "$fresh/${relative#*/}")"
        install -m 0644 -- "$file" "$fresh/${relative#*/}" || fail "cannot install $relative"
        printf '   %s %s\n' "$(sha256sum < "$file" | cut -c 1-64)" "$relative"
    done
    mv -- "$fresh" "$resource_lib/$top" || fail "cannot rename $fresh to $resource_lib/$top"
    chmod -R a-w -- "$resource_lib/$top"
done
chmod a-w -- "$resource_lib"
rm -rf -- "$build_root"

# ---------------------------------------------------------------------------
# 7. The macOS and Windows link inputs, from STXlib. The seed directory is
# open; each script leaves it so.

bash "$here/libsystem.sh" --stxlib "$stxlib" --commit "$stxlib_commit" --seed "$seed_root" \
    || fail "libsystem.sh failed"
bash "$here/implibs.sh" --stxlib "$stxlib" --commit "$stxlib_commit" --seed "$seed_root" \
    || fail "implibs.sh failed"

# ---------------------------------------------------------------------------
# 8. Lock and close the seed.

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
grep -E '^(source|link |gap |identity) ' "$seed_root/seed.lock" | sed 's/^/   /' || true
step "commit $seed_root/seed.lock as mir/boot/seed.lock"
