#!/usr/bin/env bash
# MIR.Boot seed: the Windows import libraries (mir/boot/SEED.md).
#
# Run on the build host as the yard's user, by runtimes.sh before it writes
# the lock, or alone (then run lock.sh after it):
#   bash mir/boot/seed/implibs.sh --stxlib DIR [--commit C] [--seed DIR]
#
# Makes, for x86-64 and AArch64 Windows, one import library per definition
# file of STXlib's src/hosted/windows/api/lib/, read from the STXlib
# repository DIR at commit C (default the pinned 0b2c5d50), never from its
# working tree. For AArch64 a file of the same name under lib/arm64/ replaces
# the common one. Each library is made by the seed's
#   bin/llvm-dlltool -m <i386:x86-64|arm64> -d <name>.def -l <name>.lib
# twice, in two empty directories, and both makes must give identical bytes.
# The libraries go to <seed>/windows/x86_64/ and <seed>/windows/aarch64/,
# with <seed>/windows/sources.txt naming the STXlib commit and the SHA-256 of
# every definition file read; <seed>/windows/ is replaced as a whole. Files of
# lib/ that are not definition files (uuid.c) are not import libraries and
# are not read.
#
# Reads the seed and the STXlib repository; writes only <seed>/windows/. The
# seed directory is made writable for the write and restored to its former
# state. A failure leaves <seed>/windows/ as it was and names its cause.
set -euo pipefail
shopt -s inherit_errexit
umask 022

seed_root=/home/fable/mir/seed
stxlib=""
commit=0b2c5d509663c618682bf92ae175ec827aecf1ff
readonly lib_dir=src/hosted/windows/api/lib
readonly archs=(x86_64 aarch64)
declare -A machine=([x86_64]=i386:x86-64 [aarch64]=arm64)

fail() { printf 'implibs.sh: %s\n' "$*" >&2; exit 1; }
step() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case $1 in
        --stxlib) [ $# -ge 2 ] || fail "--stxlib needs a directory"; stxlib=$2; shift 2 ;;
        --commit) [ $# -ge 2 ] || fail "--commit needs a commit"; commit=$2; shift 2 ;;
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
[ -n "$stxlib" ] || fail "--stxlib names the STXlib repository; nothing written"
case $seed_root in /?*) ;; *) fail "the seed directory must be absolute: $seed_root" ;; esac
for tool in git tar sha256sum cmp; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool; nothing written"
done
[ -x "$seed_root/bin/llvm-dlltool" ] || fail "no seed llvm-dlltool at $seed_root/bin; nothing written"
full_commit=$(git -C "$stxlib" rev-parse --verify --quiet "$commit^{commit}") \
    || fail "$stxlib has no commit $commit; nothing written"

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

step "reading $lib_dir from STXlib $full_commit"
mkdir -p -- "$work/stxlib"
git -C "$stxlib" archive "$full_commit" -- "$lib_dir" | tar -x -C "$work/stxlib" \
    || fail "cannot read $lib_dir at $full_commit; nothing written"
defs=$work/stxlib/$lib_dir
names=()
while IFS= read -r file; do
    names+=("${file%.def}")
done < <(cd -- "$defs" && find . -maxdepth 1 -type f -name '*.def' -printf '%f\n' | LC_ALL=C sort)
[ "${#names[@]}" -gt 0 ] || fail "no definition file in $lib_dir at $full_commit; nothing written"
# An AArch64 variant without a common file of its name would be missed.
while IFS= read -r file; do
    [ -f "$defs/$file" ] || fail "$lib_dir/arm64/$file has no common file of its name; nothing written"
done < <(cd -- "$defs" && { find arm64 -maxdepth 1 -type f -name '*.def' -printf '%f\n' 2> /dev/null || true; } | LC_ALL=C sort)

# The definition file of one library for one architecture, relative to lib/.
def_for() {
    local arch=$1 name=$2
    if [ "$arch" = aarch64 ] && [ -f "$defs/arm64/$name.def" ]; then
        printf 'arm64/%s.def\n' "$name"
    else
        printf '%s.def\n' "$name"
    fi
}

# Makes every library of every architecture into $1/<arch>/.
make_all() {
    local out=$1 arch name def
    for arch in "${archs[@]}"; do
        mkdir -p -- "$out/$arch"
        for name in "${names[@]}"; do
            def=$(def_for "$arch" "$name")
            # The definition file is read from inside lib/, under a relative
            # name, so that no directory of this run reaches the library.
            (cd -- "$defs" && "$seed_root/bin/llvm-dlltool" -m "${machine[$arch]}" -d "$def" -l "$out/$arch/$name.lib") \
                || fail "llvm-dlltool cannot make $name.lib for $arch from $def; nothing written"
        done
    done
}

step "making ${#names[@]} import libraries for each of ${archs[*]}"
make_all "$work/first"
make_all "$work/second"
for arch in "${archs[@]}"; do
    for name in "${names[@]}"; do
        cmp -s -- "$work/first/$arch/$name.lib" "$work/second/$arch/$name.lib" \
            || fail "two makes of $arch/$name.lib differ; nothing written"
    done
done
printf '   both makes gave identical bytes\n'

{
    printf 'stxlib %s\n' "$full_commit"
    for name in "${names[@]}"; do
        printf 'sha256 %s %s/%s.def\n' "$(sha256sum < "$defs/$name.def" | cut -c 1-64)" "$lib_dir" "$name"
        if [ -f "$defs/arm64/$name.def" ]; then
            printf 'sha256 %s %s/arm64/%s.def\n' "$(sha256sum < "$defs/arm64/$name.def" | cut -c 1-64)" "$lib_dir" "$name"
        fi
    done
} > "$work/first/sources.txt"

step "installing $seed_root/windows/"
root_was_writable=no
[ ! -w "$seed_root" ] || root_was_writable=yes
chmod u+w -- "$seed_root" || fail "cannot make $seed_root writable; nothing written"
for old in "$seed_root/.windows.new" "$seed_root/windows.old"; do
    if [ -e "$old" ]; then
        chmod -R u+w -- "$old"
        rm -rf -- "$old"
    fi
done
mkdir -- "$seed_root/.windows.new"
install -m 0644 -- "$work/first/sources.txt" "$seed_root/.windows.new/sources.txt"
for arch in "${archs[@]}"; do
    mkdir -- "$seed_root/.windows.new/$arch"
    for name in "${names[@]}"; do
        install -m 0644 -- "$work/first/$arch/$name.lib" "$seed_root/.windows.new/$arch/$name.lib"
        printf '   %s windows/%s/%s.lib\n' "$(sha256sum < "$work/first/$arch/$name.lib" | cut -c 1-64)" "$arch" "$name"
    done
done
if [ -e "$seed_root/windows" ]; then
    chmod -R u+w -- "$seed_root/windows"
    mv -- "$seed_root/windows" "$seed_root/windows.old"
fi
mv -- "$seed_root/.windows.new" "$seed_root/windows"
rm -rf -- "$seed_root/windows.old"
chmod -R a-w -- "$seed_root/windows"
if [ "$root_was_writable" = no ]; then
    chmod a-w -- "$seed_root"
fi
step "written; seed.lock is stale until lock.sh runs (runtimes.sh runs it)"
