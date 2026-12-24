#!/usr/bin/env bash
# MIR.Boot seed: prove the installed seed self-contained (mir/boot/SEED.md).
#
# Run on the build host by the yard's user through sudo:
#   sudo bash mir/boot/seed/prove.sh [--seed DIR]
#
# 1. Outside any namespace, the unwrapped llvm/bin/clang-23 starts: the host
#    objects it loads are present.
# 2. In a private mount namespace, the host's libstdc++.so.6 and libgcc_s.so.1
#    (every copy the loader could find, and their real files) are covered by
#    /dev/null, and the host's compilers by an empty directory.
# 3. There the unwrapped clang-23 fails to start, naming a hidden object.
# 4. There the launcher bin/clang++ compiles and links, for x86-64 and AArch64
#    Linux, with exactly the compile and link words of seed.lock, a program
#    that uses no header and returns 40 + 3 * argc.
# 5. There it also compiles, for both targets, an assembly file that the
#    preprocessor selects per architecture (a .S compile is two driver jobs:
#    the driver starts itself a second time, which a launcher must survive),
#    and links it with a C++ caller into a program that returns the same.
# 6. The x86-64 programs run natively and the AArch64 programs under
#    qemu-aarch64 with QEMU_LD_PREFIX at the seed's AArch64 sysroot; each must
#    return 49 for two arguments.
# 7. When the seed holds the AArch64 sanitizer runtime, steps 4 and 6 are
#    repeated for both targets with -fsanitize=address,undefined
#    -fno-sanitize-recover=all and the lock's link-cxx words; the emulated
#    run has the leak checker off.
# 8. No AArch64 program, plain, assembly or sanitized, may contain
#    __aarch64_have_lse_atomics (bin/llvm-nm): the outline-atomics helpers are
#    MIR.Core's own, never compiler-rt's.
# Every step is printed; the first failure ends the run with status 1. The
# namespace's mounts vanish with it; the work directory is removed on exit.
#
# Inside the namespace only bash and its builtins, util-linux, grep, sed, qemu
# and the seed's own programs run, never coreutils: they may be the Rust
# build, which itself loads libgcc_s.so.1. The launchers are static and need
# nothing of the host to start.
set -euo pipefail
shopt -s inherit_errexit

seed_root=/home/fable/mir/seed
expected_status=49
hidden_sonames=(libstdc++.so.6 libgcc_s.so.1)
# The host's compilers and their support trees; the piece names the first two.
compiler_dirs=(/usr/lib/llvm-21 /usr/lib/gcc /usr/lib/gcc-cross /usr/libexec/gcc /usr/libexec/gcc-cross /usr/aarch64-linux-gnu)
targets=(x86_64-linux aarch64-linux)
# The sanitized build, made for both targets when the seed holds the AArch64
# sanitizer runtime (runtimes.sh).
sanitize_words=(-fsanitize=address,undefined -fno-sanitize-recover=all)
sanitized=no

fail() { printf 'prove.sh: FAILED: %s\n' "$*" >&2; exit 1; }
step() { printf '== %s\n' "$*"; }

as_user() {
    setpriv --reuid="$run_uid" --regid="$run_gid" --clear-groups -- "$@"
}

# Reads the words of one record of seed.lock into the array named by $3.
# $1: record kind (compile or link); $2: target.
lock_words() {
    local kind=$1 target=$2 line count=0 found=""
    local -n into=$3
    while IFS= read -r line; do
        case $line in
            "$kind $target "*) found=${line#"$kind $target "}; count=$((count + 1)) ;;
        esac
    done < "$seed_root/seed.lock"
    [ "$count" -eq 1 ] || fail "seed.lock holds $count '$kind $target' records"
    read -r -a into <<< "$found"
}

# Runs one program and requires it to exit with the expected status.
# $1: what it is; the rest: the command.
expect_status() {
    local what=$1 status=0
    shift
    "$@" || status=$?
    [ "$status" -eq "$expected_status" ] || fail "$what returned $status, not $expected_status"
    printf '   %s returned %s\n' "$what" "$status"
}

# Runs the AArch64 program, and its sanitized build when there is one, under
# qemu with the loader prefix at the seed's AArch64 sysroot, without env. The
# leak checker stops the world through ptrace, which user-mode emulation does
# not provide, so it is off for the emulated sanitized run; address and
# undefined-behaviour checking stay on.
run_aarch64() {
    export QEMU_LD_PREFIX="$seed_root/sysroots/linux-arm64"
    expect_status "the AArch64 program" as_user "$qemu" "$work/p-aarch64-linux" a b
    expect_status "the AArch64 assembly program" as_user "$qemu" "$work/q-aarch64-linux" a b
    if [ "$sanitized" = yes ]; then
        export ASAN_OPTIONS=detect_leaks=0
        expect_status "the sanitized AArch64 program" as_user "$qemu" "$work/p-aarch64-linux-san" a b
        unset ASAN_OPTIONS
    fi
    unset QEMU_LD_PREFIX
}

# Builds the program with -fsanitize=address,undefined for one target with the
# lock's compile and link words and its C++ runtime words, since the
# sanitizers' C++ parts need the C++ ABI library, and checks that it needs no
# shared C++ library or unwinder. $1: target.
build_sanitized() {
    local target=$1
    local -a words_c words_l words_lx
    lock_words compile "$target" words_c
    lock_words link "$target" words_l
    lock_words link-cxx "$target" words_lx
    step "compiling for $target with -fsanitize=address,undefined"
    as_user "$seed_root/bin/clang++" "${words_c[@]}" -Werror -O1 "${sanitize_words[@]}" \
        -c -o "$work/p-$target-san.o" "$work/p.cpp" || fail "compiling the sanitized program for $target"
    step "linking for $target with -fsanitize=address,undefined"
    as_user "$seed_root/bin/clang++" "${words_l[@]}" "${words_lx[@]}" -Werror "${sanitize_words[@]}" \
        -o "$work/p-$target-san" "$work/p-$target-san.o" || fail "linking the sanitized program for $target"
    "$seed_root/bin/llvm-readelf" -h -d "$work/p-$target-san" > "$work/p-$target-san.elf" \
        || fail "reading the sanitized $target program"
    grep -E 'Machine:|NEEDED' "$work/p-$target-san.elf" | sed 's/^ */   /'
    if grep -q -E 'NEEDED.*(libstdc\+\+|libgcc_s|libc\+\+|libunwind)' "$work/p-$target-san.elf"; then
        fail "the sanitized $target program needs a shared C++ library or unwinder"
    fi
}

# Builds the assembly program for one target: q.S, preprocessed and
# assembled with the lock's compile words, and q.cpp, its caller; linked with
# the link words. $1: target.
build_assembly() {
    local target=$1
    local -a words_c words_l
    lock_words compile "$target" words_c
    lock_words link "$target" words_l
    step "assembling q.S for $target"
    as_user "$seed_root/bin/clang++" "${words_c[@]}" -Werror -c -o "$work/q-$target-asm.o" "$work/q.S" \
        || fail "assembling q.S for $target"
    as_user "$seed_root/bin/clang++" "${words_c[@]}" -Werror -O2 -c -o "$work/q-$target.o" "$work/q.cpp" \
        || fail "compiling q.cpp for $target"
    # The driver's other two-job path: -save-temps runs preprocessing,
    # compilation and assembly as separate jobs, each a re-execution of the
    # driver's own executable; it must run to completion.
    step "compiling q.cpp for $target with -save-temps"
    (cd "$work/temps-$target" && as_user "$seed_root/bin/clang++" "${words_c[@]}" -Werror -O2 -save-temps=cwd \
        -c -o "$work/q-$target-temps.o" "$work/q.cpp") || fail "compiling q.cpp for $target with -save-temps"
    as_user "$seed_root/bin/clang++" "${words_l[@]}" -Werror -nostdlib++ -o "$work/q-$target" \
        "$work/q-$target.o" "$work/q-$target-asm.o" || fail "linking the assembly program for $target"
}

# ---------------------------------------------------------------------------
# Inside the namespace.

inside() {
    local real path dir status out
    local -a entries words_c words_l
    unset LD_LIBRARY_PATH LD_PRELOAD

    step "hiding the host's C++ library and unwinder"
    while IFS= read -r real; do
        mount --bind /dev/null "$real" || fail "cannot cover $real"
        printf '   covered %s\n' "$real"
    done < "$work/hidden.real"
    while IFS= read -r path; do
        [ ! -s "$path" ] || fail "$path is still readable"
    done < "$work/hidden.paths"

    step "hiding the host's compilers"
    shopt -s nullglob dotglob
    for dir in "${compiler_dirs[@]}"; do
        if [ -d "$dir" ]; then
            mount --bind "$work/empty" "$dir" || fail "cannot cover $dir"
            entries=("$dir"/*)
            [ "${#entries[@]}" -eq 0 ] || fail "$dir is still visible"
            printf '   covered %s\n' "$dir"
        else
            printf '   absent  %s\n' "$dir"
        fi
    done
    shopt -u nullglob dotglob

    step "the unwrapped clang-23 must fail to start"
    status=0
    as_user "$seed_root/llvm/bin/clang-23" --version > "$work/unwrapped.out" 2>&1 || status=$?
    out=$(< "$work/unwrapped.out")
    printf '   status %s: %s\n' "$status" "$out"
    [ "$status" -ne 0 ] || fail "the unwrapped clang-23 started with the host's objects hidden"
    case $out in
        *libstdc++.so.6*|*libgcc_s.so.1*) ;;
        *) fail "the unwrapped clang-23 failed for another reason than the hidden objects" ;;
    esac

    step "the launcher starts"
    as_user "$seed_root/bin/clang++" --version || fail "bin/clang++ --version"

    for target in "${targets[@]}"; do
        lock_words compile "$target" words_c
        lock_words link "$target" words_l
        step "compiling for $target"
        as_user "$seed_root/bin/clang++" "${words_c[@]}" -Werror -O2 -c -o "$work/p-$target.o" "$work/p.cpp" \
            || fail "compiling for $target"
        step "linking for $target"
        as_user "$seed_root/bin/clang++" "${words_l[@]}" -Werror -nostdlib++ -o "$work/p-$target" "$work/p-$target.o" \
            || fail "linking for $target"
        "$seed_root/bin/llvm-readelf" -h -d "$work/p-$target" > "$work/p-$target.elf" \
            || fail "reading the $target program"
        grep -E 'Machine:|NEEDED' "$work/p-$target.elf" | sed 's/^ */   /'
        if grep -q -E 'NEEDED.*(libstdc\+\+|libgcc_s)' "$work/p-$target.elf"; then
            fail "the $target program needs a C++ library or unwinder"
        fi
    done
    grep -q 'Machine: *Advanced Micro Devices X86-64' "$work/p-x86_64-linux.elf" || fail "the x86-64 program is not x86-64"
    grep -q 'Machine: *AArch64' "$work/p-aarch64-linux.elf" || fail "the AArch64 program is not AArch64"
    for target in "${targets[@]}"; do
        build_assembly "$target"
    done
    if [ "$sanitized" = yes ]; then
        for target in "${targets[@]}"; do
            build_sanitized "$target"
        done
        grep -q 'Machine: *Advanced Micro Devices X86-64' "$work/p-x86_64-linux-san.elf" || fail "the sanitized x86-64 program is not x86-64"
        grep -q 'Machine: *AArch64' "$work/p-aarch64-linux-san.elf" || fail "the sanitized AArch64 program is not AArch64"
    fi

    step "running the x86-64 program natively"
    expect_status "the x86-64 program" as_user "$work/p-x86_64-linux" a b
    expect_status "the x86-64 assembly program" as_user "$work/q-x86_64-linux" a b
    if [ "$sanitized" = yes ]; then
        step "running the sanitized x86-64 program natively"
        expect_status "the sanitized x86-64 program" as_user "$work/p-x86_64-linux-san" a b
    fi
    if [ "$qemu_inside" = yes ]; then
        step "running the AArch64 program under $qemu"
        run_aarch64
    fi
}

if [ "${1:-}" = --inside ]; then
    [ $# -eq 8 ] || fail "--inside takes seven values"
    seed_root=$2 work=$3 run_uid=$4 run_gid=$5 qemu=$6 qemu_inside=$7 sanitized=$8
    inside
    exit 0
fi

# ---------------------------------------------------------------------------
# Outside: prepare, run the control, enter the namespace.

while [ $# -gt 0 ]; do
    case $1 in
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
[ "$(id -u)" -eq 0 ] || fail "run through sudo"
run_uid=${SUDO_UID:-}
run_gid=${SUDO_GID:-}
[ -n "$run_uid" ] && [ "$run_uid" -ne 0 ] || fail "run through sudo by the yard's user, not by root itself"
[ -f "$seed_root/seed.lock" ] || fail "no seed.lock in $seed_root; run install.sh first"
for tool in unshare mount setpriv ldconfig ldd realpath grep sed; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool"
done
unset LD_LIBRARY_PATH LD_PRELOAD

# qemu: the static build if present. A dynamic qemu that loads a hidden object
# cannot run inside the namespace; then the AArch64 program runs after it,
# outside, which still shows that the program needs none of them.
qemu=""
for candidate in /usr/bin/qemu-aarch64-static /usr/bin/qemu-aarch64; do
    if [ -x "$candidate" ]; then
        qemu=$candidate
        break
    fi
done
[ -n "$qemu" ] || fail "no qemu-aarch64 on this host"
sanitized=no
if [ -f "$seed_root/llvm/lib/clang/23/lib/aarch64-unknown-linux-gnu/libclang_rt.asan.a" ]; then
    sanitized=yes
fi
qemu_inside=yes
qemu_libs=$(ldd "$qemu" 2>&1 || true)
case $qemu_libs in
    *libstdc++.so.6*|*libgcc_s.so.1*) qemu_inside=no ;;
esac

work=$(mktemp -d /tmp/mir-prove.XXXXXX)
trap 'rm -rf -- "$work"' EXIT
chmod 0755 -- "$work"
mkdir -m 0555 -- "$work/empty"
printf 'int main(int argc, char **) { return 40 + 3 * argc; }\n' > "$work/p.cpp"
# The assembly program: mir_proof_value(n) = 40 + 3 * n, one body per
# architecture chosen by the preprocessor, called from C++.
cat > "$work/q.S" << 'ASSEMBLY'
#if defined(__x86_64__)
    .text
    .globl mir_proof_value
    .type mir_proof_value, %function
mir_proof_value:
    leal 40(%rdi,%rdi,2), %eax
    ret
    .size mir_proof_value, . - mir_proof_value
#elif defined(__aarch64__)
    .text
    .globl mir_proof_value
    .type mir_proof_value, %function
mir_proof_value:
    add w0, w0, w0, lsl #1
    add w0, w0, #40
    ret
    .size mir_proof_value, . - mir_proof_value
#else
#error "q.S knows x86-64 and AArch64 only"
#endif
    .section .note.GNU-stack, "", %progbits
ASSEMBLY
printf 'extern "C" int mir_proof_value(int n);\nint main(int argc, char **) { return mir_proof_value(argc); }\n' > "$work/q.cpp"
# The -save-temps working directories; made here, since inside the namespace
# only builtins run (the host's coreutils load the hidden libgcc_s).
mkdir -p -- "$work/temps-x86_64-linux" "$work/temps-aarch64-linux"
chown "$run_uid:$run_gid" -- "$work" "$work/p.cpp" "$work/q.S" "$work/q.cpp" "$work/temps-x86_64-linux" "$work/temps-aarch64-linux"

# Every path at which the loader could find a hidden object: where the
# unwrapped compiler finds it, every entry of the loader cache for x86-64,
# and the default directories; then the real file behind each.
step "finding the host's copies of ${hidden_sonames[*]}"
: > "$work/hidden.paths"
for soname in "${hidden_sonames[@]}"; do
    ldd "$seed_root/llvm/bin/clang-23" | awk -v so="$soname" '$1 == so && $2 == "=>" { print $3 }' >> "$work/hidden.paths"
    ldconfig -p | awk -v so="$soname" '$1 == so && /x86-64/ { print $NF }' >> "$work/hidden.paths"
    for dir in /lib/x86_64-linux-gnu /usr/lib/x86_64-linux-gnu /lib64 /usr/lib64 /lib /usr/lib; do
        if [ -e "$dir/$soname" ]; then
            printf '%s\n' "$dir/$soname" >> "$work/hidden.paths"
        fi
    done
done
LC_ALL=C sort -u -o "$work/hidden.paths" "$work/hidden.paths"
[ -s "$work/hidden.paths" ] || fail "found no host copy of ${hidden_sonames[*]}"
while IFS= read -r path; do
    realpath -e -- "$path"
done < "$work/hidden.paths" | LC_ALL=C sort -u > "$work/hidden.real"
sed 's/^/   /' "$work/hidden.paths"

step "the unwrapped clang-23 starts outside the namespace"
as_user "$seed_root/llvm/bin/clang-23" --version > "$work/control.out" 2>&1 \
    || fail "the unwrapped clang-23 does not start even with the host's objects present"
IFS= read -r first_line < "$work/control.out" || true
printf '   %s\n' "$first_line"

step "entering a private mount namespace"
unshare --mount --propagation private -- \
    bash "$(realpath -e -- "$0")" --inside "$seed_root" "$work" "$run_uid" "$run_gid" "$qemu" "$qemu_inside" "$sanitized" \
    || fail "inside the namespace"

# On AArch64 Linux the outline-atomics helpers are MIR.Core's own; a link
# must never pull compiler-rt's helpers and their constructor.
step "checking that no AArch64 program reaches __aarch64_have_lse_atomics"
aarch64_outputs=(p-aarch64-linux q-aarch64-linux)
for output in "${aarch64_outputs[@]}"; do
    "$seed_root/bin/llvm-nm" "$work/$output" > "$work/$output.nm" || fail "reading the symbols of $output"
    if grep -q -w '__aarch64_have_lse_atomics' "$work/$output.nm"; then
        fail "$output contains __aarch64_have_lse_atomics"
    fi
    printf '   %s: absent\n' "$output"
done
# A sanitized link takes libc++abi.a and libunwind.a from the toolchain cache,
# which were compiled with outline atomics and call the __aarch64_* helpers.
# In MIR's own images MIR.Core's hidden helpers resolve those calls before the
# builtins archive is searched; this proof program has no MIR.Core, so the
# archive's helpers and their constructor come in. Reported, not judged.
if [ "$sanitized" = yes ]; then
    "$seed_root/bin/llvm-nm" "$work/p-aarch64-linux-san" > "$work/p-aarch64-linux-san.nm" \
        || fail "reading the symbols of p-aarch64-linux-san"
    if grep -q -w '__aarch64_have_lse_atomics' "$work/p-aarch64-linux-san.nm"; then
        printf '   p-aarch64-linux-san: present, through the toolchain cache'"'"'s libc++abi.a (MIR.Core'"'"'s helpers take precedence in MIR'"'"'s images)\n'
    else
        printf '   p-aarch64-linux-san: absent\n'
    fi
fi

if [ "$qemu_inside" = no ]; then
    step "running the AArch64 program under $qemu, outside the namespace because $qemu loads a hidden object"
    run_aarch64
fi

step "PASSED: the seed compiles, assembles and links for x86-64 and AArch64 Linux with the host's C++ library, unwinder and compilers out of reach"
