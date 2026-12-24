#!/usr/bin/env bash
# MIR.Boot: the one seed command that compiles seedbuild (mir/boot/MANIFEST.md).
#
# Run on the build host, under slot, from any directory:
#   bash mir/boot/seedbuild.sh <out-dir>
#
# Compiles and links mir/boot/seedbuild.cpp in one command of the seed's
# clang++ with the `compile x86_64-linux` and `link x86_64-linux` words of
# mir/boot/seed.lock, the dialect's flags and -O2, writes <out-dir>/seedbuild
# through a temporary sibling, and prints nothing else on success. The seed is
# $MIR_SEED (default $HOME/mir/seed).
set -euo pipefail

fail() { printf 'seedbuild.sh: %s\n' "$*" >&2; exit 1; }

[ $# -eq 1 ] || fail "usage: seedbuild.sh <out-dir>"
out=$1
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
seed=${MIR_SEED:-$HOME/mir/seed}
lock=$root/mir/boot/seed.lock

[ -x "$seed/bin/clang++" ] || fail "no seed compiler at $seed/bin/clang++"
[ -f "$lock" ] || fail "no lock at $lock"

# The words of one record `<kind> x86_64-linux <words...>`, exactly one record.
record_words() {
    local kind=$1 count
    count=$(awk -v kind="$kind" '$1 == kind && $2 == "x86_64-linux" { n += 1 } END { print n + 0 }' "$lock")
    [ "$count" -eq 1 ] || fail "$lock holds $count '$kind x86_64-linux' records, not one"
    awk -v kind="$kind" '$1 == kind && $2 == "x86_64-linux" {
        line = ""
        for (i = 3; i <= NF; i += 1) line = line (i > 3 ? " " : "") $i
        print line
    }' "$lock"
}

read -r -a compile_words <<< "$(record_words compile)"
read -r -a link_words <<< "$(record_words link)"
dialect=(-std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc -nostdinc++
         -ffp-contract=off -fno-fast-math -fvisibility=hidden -Wall -Wextra -Werror)

mkdir -p -- "$out"
out=$(cd -- "$out" && pwd -P)
cd -- "$root"
"$seed/bin/clang++" "${compile_words[@]}" "${link_words[@]}" "${dialect[@]}" -O2 \
    -ffile-compilation-dir=/mir -nostdlib++ mir/boot/seedbuild.cpp -o "$out/seedbuild.new"
mv -f -- "$out/seedbuild.new" "$out/seedbuild"
