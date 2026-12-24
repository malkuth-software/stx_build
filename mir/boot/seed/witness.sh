#!/usr/bin/env bash
# MIR.Boot seed: install and pin the witness compiler (mir/boot/SEED.md).
#
# Run on the build host through sudo:
#   sudo bash mir/boot/seed/witness.sh [--version V] [--seed DIR] > witness.lock
#
# Installs the host's packaged GNU C++ compiler g++-15 at exactly version V
# (by default 15.2.0-16ubuntu1) without recommended packages and without the
# unversioned gcc, g++ or cpp packages, so that no cc, c++, gcc or g++ command
# appears or changes. Then prints witness.lock to standard output, which the
# integrator commits as mir/boot/witness.lock; everything else goes to
# standard error. Does nothing else with the witness.
#
# witness.lock is a compiler lock like seed.lock: it names the compiler, its
# warning and placement words and, for x86-64 Linux only, its compile and
# link words, over the seed's x86-64 sysroot, so that the witness links
# against the same glibc and crt objects as the seed.
set -euo pipefail
shopt -s inherit_errexit

version=15.2.0-16ubuntu1
seed_root=/home/fable/mir/seed
compiler=/usr/bin/g++-15
roots=(g++-15 gcc-15 cpp-15 libstdc++-15-dev libgcc-15-dev binutils)
# Unversioned packages whose installation would change the host's default
# compiler commands.
forbidden=" gcc g++ cpp c++ "
commands=(/usr/bin/cc /usr/bin/c++ /usr/bin/gcc /usr/bin/g++ /usr/bin/cpp)

fail() { printf 'witness.sh: %s\n' "$*" >&2; exit 1; }
step() { printf '== %s\n' "$*" >&2; }

while [ $# -gt 0 ]; do
    case $1 in
        --version) [ $# -ge 2 ] || fail "--version needs a value"; version=$2; shift 2 ;;
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
[ "$(id -u)" -eq 0 ] || fail "run through sudo"

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

command_state() {
    local c
    for c in "${commands[@]}"; do
        if [ -e "$c" ] || [ -L "$c" ]; then
            printf '%s -> %s\n' "$c" "$(readlink -f -- "$c")"
        else
            printf '%s absent\n' "$c"
        fi
    done
}

# ---------------------------------------------------------------------------
# Install.

step "checking that g++-15 $version is available"
apt-cache madison g++-15 | awk -F '|' '{ gsub(/ /, "", $2); print $2 }' > "$work/available"
grep -q -x -F -- "$version" "$work/available" \
    || fail "g++-15 $version is not in the package lists (available: $(tr '\n' ' ' < "$work/available")); refresh them with apt-get update"

command_state > "$work/commands.before"

step "simulating the installation"
apt-get -s install --no-install-recommends "g++-15=$version" > "$work/simulation" \
    || fail "apt-get cannot install g++-15=$version"
while read -r word pkg rest; do
    [ "$word" = Inst ] || continue
    printf '   installs %s %s\n' "$pkg" "$rest" >&2
    case $forbidden in *" $pkg "*) fail "the installation would bring in $pkg" ;; esac
done < "$work/simulation"

step "installing g++-15 $version"
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "g++-15=$version" >&2 \
    || fail "apt-get install g++-15=$version"
[ "$(dpkg-query -W -f='${Version}' g++-15)" = "$version" ] || fail "g++-15 is not at $version after installation"

command_state > "$work/commands.after"
cmp -s "$work/commands.before" "$work/commands.after" \
    || fail "the host's compiler commands changed: $(diff "$work/commands.before" "$work/commands.after" | tr '\n' ' ')"

# ---------------------------------------------------------------------------
# The packages: the roots and the closure of their Depends and Pre-Depends
# over installed packages. An alternative is satisfied by the first
# installed package of that name (the native architecture first, then all),
# else by the first installed package that provides it.

step "resolving the installed dependency closure"
native=$(dpkg --print-architecture)
dpkg-query -W -f='${db:Status-Abbrev}\t${Package}\t${Architecture}\t${binary:Package}\t${Version}\t${Provides}\t${Depends}, ${Pre-Depends}\n' \
    > "$work/installed"

declare -A binary_of version_of deps_of provider_of
while IFS=$'\t' read -r status name arch binary pkg_version provides depends; do
    case $status in ii*) ;; *) continue ;; esac
    # One package per name: the native architecture wins over all, all over others.
    if [ -n "${binary_of[$name]:-}" ]; then
        [ "$arch" = "$native" ] || { [ "$arch" = all ] && [ "${binary_of[$name]#*:}" != "$native" ]; } || continue
    fi
    binary_of[$name]=$binary
    version_of[$binary]=$pkg_version
    deps_of[$binary]=$depends
    IFS=',' read -r -a provided <<< "$provides"
    for entry in "${provided[@]}"; do
        entry=${entry%%(*}
        entry=${entry//[[:space:]]/}
        [ -n "$entry" ] || continue
        [ -n "${provider_of[$entry]:-}" ] || provider_of[$entry]=$binary
    done
done < "$work/installed"

# The installed package satisfying one alternative, or nothing.
resolve_alternative() {
    local name=$1
    name=${name%%(*}
    name=${name//[[:space:]]/}
    name=${name%%:*}
    if [ -n "${binary_of[$name]:-}" ]; then
        printf '%s\n' "${binary_of[$name]}"
    elif [ -n "${provider_of[$name]:-}" ]; then
        printf '%s\n' "${provider_of[$name]}"
    fi
}

declare -A seen
queue=()
for root in "${roots[@]}"; do
    [ -n "${binary_of[$root]:-}" ] || fail "$root is not installed"
    queue+=("${binary_of[$root]}")
done
next=0
while [ "$next" -lt "${#queue[@]}" ]; do
    pkg=${queue[next]}
    next=$((next + 1))
    [ -z "${seen[$pkg]:-}" ] || continue
    seen[$pkg]=1
    IFS=',' read -r -a groups <<< "${deps_of[$pkg]}"
    for group in "${groups[@]}"; do
        [ -n "${group//[[:space:]]/}" ] || continue
        IFS='|' read -r -a alternatives <<< "$group"
        chosen=""
        for alternative in "${alternatives[@]}"; do
            chosen=$(resolve_alternative "$alternative")
            [ -z "$chosen" ] || break
        done
        [ -n "$chosen" ] || fail "$pkg depends on '$group', which no installed package satisfies"
        queue+=("$chosen")
    done
done

for pkg in "${!seen[@]}"; do
    printf 'package %s %s\n' "$pkg" "${version_of[$pkg]}"
done | LC_ALL=C sort > "$work/packages"

# ---------------------------------------------------------------------------
# The files: every regular file the packages own, by SHA-256 and size.

step "hashing the files of $(grep -c '^' "$work/packages") packages"
for pkg in "${!seen[@]}"; do
    dpkg -L -- "$pkg"
done > "$work/listed"
: > "$work/regular"
while IFS= read -r path; do
    if [ -f "$path" ] && [ ! -L "$path" ]; then
        printf '%s\n' "$path" >> "$work/regular"
    fi
done < "$work/listed"
LC_ALL=C sort -u -o "$work/regular" "$work/regular"
# sha256sum escapes a name holding a backslash; such a name cannot be recorded.
if grep -q '\\' "$work/regular"; then
    fail "a witness file name holds a backslash: $(grep -m 1 '\\' "$work/regular")"
fi
tr '\n' '\0' < "$work/regular" | xargs -0 -r sha256sum -- \
    | awk '{ print substr($0, 1, 64) "\t" substr($0, 67) }' > "$work/hashes"
tr '\n' '\0' < "$work/regular" | xargs -0 -r stat -c '%s %n' -- \
    | awk '{ size = $1; sub(/^[0-9]+ /, ""); print size "\t" $0 }' > "$work/sizes"
# Both listings follow the sorted list; pair them line by line.
paste "$work/hashes" "$work/sizes" \
    | awk -F '\t' '$2 != $4 { exit 1 } { print "file " $1 " " $3 " " $2 }' > "$work/files" \
    || fail "the hash and size listings of the witness disagree"

# The compiler records. GCC has no --target: g++-15 compiles for the host,
# x86-64 Linux. -nostdlib++ keeps the C++ library out of the link and
# -static-libgcc the shared unwinder; the linker is binutils' ld, pinned
# above. The builder substitutes the view directory for @VIEW@.
[ -x "$compiler" ] || fail "no $compiler after installation"
sysroot=$seed_root/sysroots/linux-x64
[ -d "$sysroot/usr/lib/x86_64-linux-gnu" ] || fail "no seed sysroot at $sysroot"
{
    printf 'compiler %s\n' "$compiler"
    printf 'warnings\n'
    printf 'placement -ffile-prefix-map=@VIEW@=/mir -fdebug-prefix-map=@VIEW@=/mir\n'
    printf 'compile x86_64-linux --sysroot=%s -Wdate-time -Werror=date-time\n' "$sysroot"
    printf 'link x86_64-linux --sysroot=%s -fuse-ld=bfd -nostdlib++ -static-libgcc -Wl,--build-id=none\n' "$sysroot"
} > "$work/compiler"

{
    printf 'witness 1\n'
    cat "$work/compiler"
    cat "$work/packages"
    cat "$work/files"
} > "$work/body"
identity=$(sha256sum < "$work/body" | cut -c 1-64)
cat "$work/body"
printf 'identity %s\n' "$identity"
step "witness.lock printed; identity $identity"
