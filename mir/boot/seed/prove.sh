#!/usr/bin/env bash
# MIR.Boot seed: prove the installed seed self-contained (mir/boot/SEED.md).
#
# Run on the build host by the yard's user through sudo:
#   sudo bash mir/boot/seed/prove.sh [--seed DIR]
#
# 1. Outside any namespace, the unwrapped llvm/bin/clang-23 starts: the host
#    objects it loads are present.
# 2. In a private mount namespace, /usr/lib, /usr/lib64, /lib and /lib64 (each
#    that is a directory rather than a link to one of the others), and
#    /usr/local/lib and /usr/libexec where they exist, are covered by an empty
#    directory, by one mount process that has loaded its libraries before the
#    first mount. No shared library of the host is reachable afterwards.
# 3. There the unwrapped clang-23 must fail to start.
# 4. There the static launcher bin/clang++ compiles and links, for x86-64 and
#    AArch64 Linux, with exactly the compile and link words of seed.lock, a
#    program that uses no header and returns 40 + 3 * argc; and, when the seed
#    holds the AArch64 sanitizer runtime, the same program for both targets
#    with -fsanitize=address,undefined -fno-sanitize-recover=all and the
#    lock's link-cxx words. Each result is read with bin/llvm-readelf.
# 5. After the namespace has ended: each result must have the right machine
#    and need no shared C++ library or unwinder; no AArch64 result may define
#    or reference __aarch64_have_lse_atomics (bin/llvm-nm); the x86-64
#    programs run natively and the AArch64 programs under qemu-aarch64 with
#    QEMU_LD_PREFIX at the seed's AArch64 sysroot, the sanitized one with the
#    leak checker off; each must return 49 for two arguments.
# Every step is printed; the first failure ends the run with status 1. The
# namespace's mounts vanish with it; the work directory is removed on exit.
#
# After its mounts the namespace's shell runs only bash builtins, the static
# launchers and what they start through the seed's own loader: every other
# program of the host is dynamically linked and could no longer start. The
# programs it produces are dynamically linked, so they run after it.
set -euo pipefail
shopt -s inherit_errexit

seed_root=/home/fable/mir/seed
expected_status=49
# The directories covered, when they are directories; links among them are
# covered through their targets.
library_dirs=(/usr/lib /usr/lib64 /lib /lib64 /usr/local/lib /usr/libexec)
targets=(x86_64-linux aarch64-linux)
sanitize_words=(-fsanitize=address,undefined -fno-sanitize-recover=all)
sanitized=no

fail() { printf 'prove.sh: FAILED: %s\n' "$*" >&2; exit 1; }
step() { printf '== %s\n' "$*"; }

as_user() {
    setpriv --reuid="$run_uid" --regid="$run_gid" --clear-groups -- "$@"
}

# Reads the words of one record of seed.lock into the array named by $3.
# $1: record kind; $2: target. Bash builtins only.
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

# ---------------------------------------------------------------------------
# Inside the namespace: one mount process, then bash builtins and the seed.

inside() {
    local dir status target
    local -a entries words_c words_l words_lx

    step "covering the host's library directories"
    mount --fstab "$work/fstab" --all || fail "mounting the empty directory over the library directories"
    shopt -s nullglob dotglob
    while IFS=' ' read -r _ dir _; do
        entries=("$dir"/*)
        [ "${#entries[@]}" -eq 0 ] || fail "$dir is still visible"
        printf '   covered %s\n' "$dir"
    done < "$work/fstab"
    shopt -u nullglob dotglob
    [ ! -e /lib64/ld-linux-x86-64.so.2 ] || fail "the host's loader is still reachable"

    step "the unwrapped clang-23 must fail to start"
    status=0
    "$seed_root/llvm/bin/clang-23" --version > "$work/unwrapped.out" 2>&1 || status=$?
    printf '   status %s: %s\n' "$status" "$(< "$work/unwrapped.out")"
    [ "$status" -ne 0 ] || fail "the unwrapped clang-23 started with the host's libraries covered"

    step "the launcher starts"
    "$seed_root/bin/clang++" --version || fail "bin/clang++ --version"

    for target in "${targets[@]}"; do
        lock_words compile "$target" words_c
        lock_words link "$target" words_l
        step "compiling for $target"
        "$seed_root/bin/clang++" "${words_c[@]}" -Werror -O2 -c -o "$work/p-$target.o" "$work/p.cpp" \
            || fail "compiling for $target"
        step "linking for $target"
        "$seed_root/bin/clang++" "${words_l[@]}" -Werror -nostdlib++ -o "$work/p-$target" "$work/p-$target.o" \
            || fail "linking for $target"
        "$seed_root/bin/llvm-readelf" -h -d "$work/p-$target" > "$work/p-$target.elf" \
            || fail "reading the $target program"
        if [ "$sanitized" = yes ]; then
            lock_words link-cxx "$target" words_lx
            step "compiling for $target with -fsanitize=address,undefined"
            "$seed_root/bin/clang++" "${words_c[@]}" -Werror -O1 "${sanitize_words[@]}" \
                -c -o "$work/p-$target-san.o" "$work/p.cpp" || fail "compiling the sanitized program for $target"
            step "linking for $target with -fsanitize=address,undefined"
            "$seed_root/bin/clang++" "${words_l[@]}" "${words_lx[@]}" -Werror "${sanitize_words[@]}" \
                -o "$work/p-$target-san" "$work/p-$target-san.o" || fail "linking the sanitized program for $target"
            "$seed_root/bin/llvm-readelf" -h -d "$work/p-$target-san" > "$work/p-$target-san.elf" \
                || fail "reading the sanitized $target program"
        fi
    done
}

if [ "${1:-}" = --inside ]; then
    [ $# -eq 4 ] || fail "--inside takes three values"
    seed_root=$2 work=$3 sanitized=$4
    inside
    exit 0
fi

# ---------------------------------------------------------------------------
# Outside: prepare, run the control, enter the namespace, then check and run.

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
[ -x "$seed_root/lib/ld-linux-x86-64.so.2" ] || fail "no seed loader in $seed_root/lib; reinstall with install.sh --replace"
for tool in unshare mount setpriv realpath grep sed; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool"
done
unset LD_LIBRARY_PATH LD_PRELOAD

qemu=""
for candidate in /usr/bin/qemu-aarch64-static /usr/bin/qemu-aarch64; do
    if [ -x "$candidate" ]; then
        qemu=$candidate
        break
    fi
done
[ -n "$qemu" ] || fail "no qemu-aarch64 on this host"
if [ -f "$seed_root/llvm/lib/clang/23/lib/aarch64-unknown-linux-gnu/libclang_rt.asan.a" ]; then
    sanitized=yes
fi

work=$(mktemp -d /tmp/mir-prove.XXXXXX)
trap 'rm -rf -- "$work"' EXIT
chmod 0755 -- "$work"
mkdir -m 0555 -- "$work/empty"
printf 'int main(int argc, char **) { return 40 + 3 * argc; }\n' > "$work/p.cpp"

# One fstab line per directory to cover, each once, by its real path: a link
# among them (merged /usr) is covered through its target.
step "finding the host's library directories"
: > "$work/fstab"
declare -A covered
for dir in "${library_dirs[@]}"; do
    [ -d "$dir" ] || { printf '   absent  %s\n' "$dir"; continue; }
    real=$(realpath -e -- "$dir")
    if [ -n "${covered[$real]:-}" ]; then
        printf '   %s is %s, covered once\n' "$dir" "$real"
        continue
    fi
    covered[$real]=1
    printf '%s %s none bind 0 0\n' "$work/empty" "$real" >> "$work/fstab"
    printf '   will cover %s\n' "$real"
done
for dir in /lib /lib64; do
    if [ -e "$dir" ]; then
        real=$(realpath -e -- "$dir")
        [ -n "${covered[$real]:-}" ] || fail "$dir resolves to $real, which is not covered"
    fi
done

step "the unwrapped clang-23 starts outside the namespace"
as_user "$seed_root/llvm/bin/clang-23" --version > "$work/control.out" 2>&1 \
    || fail "the unwrapped clang-23 does not start even with the host's libraries present"
IFS= read -r first_line < "$work/control.out" || true
printf '   %s\n' "$first_line"

step "entering a private mount namespace"
unshare --mount --propagation private -- \
    bash "$(realpath -e -- "$0")" --inside "$seed_root" "$work" "$sanitized" \
    || fail "inside the namespace"
step "the namespace has ended"

# Every output, plain and sanitized.
outputs=()
for target in "${targets[@]}"; do
    outputs+=("p-$target")
    if [ "$sanitized" = yes ]; then
        outputs+=("p-$target-san")
    fi
done

step "checking the programs"
for output in "${outputs[@]}"; do
    elf=$work/$output.elf
    grep -E 'Machine:|NEEDED' "$elf" | sed "s/^ */   $output: /"
    case $output in
        p-x86_64-linux*) grep -q 'Machine: *Advanced Micro Devices X86-64' "$elf" || fail "$output is not x86-64" ;;
        p-aarch64-linux*) grep -q 'Machine: *AArch64' "$elf" || fail "$output is not AArch64" ;;
    esac
    if grep -q -E 'NEEDED.*(libstdc\+\+|libgcc_s|libc\+\+|libunwind)' "$elf"; then
        fail "$output needs a shared C++ library or unwinder"
    fi
done

# On AArch64 Linux the outline-atomics helpers are MIR.Core's own; a link
# must never pull compiler-rt's helpers and their constructor.
step "checking that no AArch64 program reaches __aarch64_have_lse_atomics"
for output in "${outputs[@]}"; do
    case $output in p-aarch64-linux*) ;; *) continue ;; esac
    "$seed_root/bin/llvm-nm" "$work/$output" > "$work/$output.nm" || fail "reading the symbols of $output"
    if grep -q -w '__aarch64_have_lse_atomics' "$work/$output.nm"; then
        fail "$output contains __aarch64_have_lse_atomics"
    fi
    printf '   %s: absent\n' "$output"
done

chown -R "$run_uid:$run_gid" -- "$work"
step "running the x86-64 programs natively"
expect_status "the x86-64 program" as_user "$work/p-x86_64-linux" a b
if [ "$sanitized" = yes ]; then
    expect_status "the sanitized x86-64 program" as_user "$work/p-x86_64-linux-san" a b
fi

# The leak checker stops the world through ptrace, which user-mode emulation
# does not provide, so it is off for the emulated sanitized run; address and
# undefined-behaviour checking stay on.
step "running the AArch64 programs under $qemu"
export QEMU_LD_PREFIX="$seed_root/sysroots/linux-arm64"
expect_status "the AArch64 program" as_user "$qemu" "$work/p-aarch64-linux" a b
if [ "$sanitized" = yes ]; then
    export ASAN_OPTIONS=detect_leaks=0
    expect_status "the sanitized AArch64 program" as_user "$qemu" "$work/p-aarch64-linux-san" a b
    unset ASAN_OPTIONS
fi
unset QEMU_LD_PREFIX

step "PASSED: the seed compiles and links for x86-64 and AArch64 Linux with no shared library of the host reachable"
