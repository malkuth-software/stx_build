#!/usr/bin/env bash
# MIR.Boot seed: prepare the seed's publication (mir/boot/SEED.md).
#
# Prepared, not run: publication is the owner's decision and goes to the
# Coordinator. When the owner rules for it, the integrator runs on the host
#   bash mir/boot/seed/publish.sh [--seed DIR] [--out DIR]
# which verifies the seed against its lock, packs it into one deterministic
# archive (or one per top-level folder if the whole exceeds the 2 GiB limit
# of a release asset), writes each archive's SHA-256 beside it, and prints the
# gh command that would publish them with the lock. It runs no gh command and
# touches no remote.
set -euo pipefail
shopt -s inherit_errexit

seed_root=/home/fable/mir/seed
out_root=/home/fable/mir/publish
here=$(cd "$(dirname "$0")" && pwd -P)
limit=2147483648
repository=malkuth-software/stx_build

fail() { printf 'publish.sh: %s\n' "$*" >&2; exit 1; }
step() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case $1 in
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        --out) [ $# -ge 2 ] || fail "--out needs a directory"; out_root=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
for tool in tar zstd sha256sum stat; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool"
done

step "verifying the seed against its lock"
bash "$here/verify.sh" --seed "$seed_root"
identity=$(sed -n 's/^identity \([0-9a-f]\{64\}\)$/\1/p' "$seed_root/seed.lock")
[ -n "$identity" ] || fail "no identity in $seed_root/seed.lock"
short=${identity:0:16}
tag=mir-seed-$short
out=$out_root/$tag
[ ! -e "$out" ] || fail "$out exists; remove it to prepare again"
case $out in "$seed_root"|"$seed_root"/*) fail "the output may not lie inside the seed" ;; esac
mkdir -p -- "$out"
printf '   tar: %s\n   zstd: %s\n' "$(tar --version | head -n 1)" "$(zstd --version)"

# One archive of the named members of the seed directory. Names sorted,
# times zero, owners zero by number, no access or change times, extended
# header names free of process identifiers; POSIX format, which the pax
# options require. zstd on one thread, so the frame does not depend on the
# host's processor count.
pack() {
    local archive=$1
    shift
    tar --format=posix --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
        --pax-option=exthdr.name=%d/PaxHeaders/%f,delete=atime,delete=ctime \
        -C "$seed_root" -c -- "$@" \
        | zstd -19 -T1 -q -c > "$out/$archive"
    (cd -- "$out" && sha256sum -- "$archive" > "$archive.sha256")
    printf '   %s %s bytes\n' "$archive" "$(stat -c %s -- "$out/$archive")"
}

members=(bin install.record lib llvm macos runtimes seed.lock src sysroots windows)
step "packing the seed"
pack "$tag.tar.zst" "${members[@]}"
assets=("$out/$tag.tar.zst" "$out/$tag.tar.zst.sha256")
if [ "$(stat -c %s -- "$out/$tag.tar.zst")" -ge "$limit" ]; then
    step "the archive reaches 2 GiB; packing one archive per top-level folder"
    rm -f -- "$out/$tag.tar.zst" "$out/$tag.tar.zst.sha256"
    assets=()
    for part in bin lib llvm macos runtimes src sysroots windows; do
        pack "$tag-$part.tar.zst" "$part"
        [ "$(stat -c %s -- "$out/$tag-$part.tar.zst")" -lt "$limit" ] \
            || fail "$tag-$part.tar.zst alone reaches 2 GiB; split it below its top level"
        assets+=("$out/$tag-$part.tar.zst" "$out/$tag-$part.tar.zst.sha256")
    done
    # The two root files travel in their own part.
    pack "$tag-meta.tar.zst" install.record seed.lock
    assets+=("$out/$tag-meta.tar.zst" "$out/$tag-meta.tar.zst.sha256")
fi

cp -- "$seed_root/seed.lock" "$out/seed.lock"
assets+=("$out/seed.lock")
{
    printf 'The pinned seed of MIR: Clang 23.1.7 cut gf2 with its runtimes and sysroots, as described by seed.lock.\n\n'
    printf 'Identity: %s\n' "$identity"
    grep -E '^(patchset|glibc-minimum|hostlib) ' "$seed_root/seed.lock"
    printf '\nUnpack into /home/fable/mir/seed and check with mir/boot/seed/verify.sh.\n'
} > "$out/NOTES"

step "prepared in $out; publication is the owner's decision. The command, not run:"
printf 'gh release create %s --repo %s --title "MIR seed %s" --notes-file %s' "$tag" "$repository" "$short" "$out/NOTES"
for asset in "${assets[@]}"; do
    printf ' %s' "$asset"
done
printf '\n'
