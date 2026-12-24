#!/usr/bin/env bash
# MIR.Boot seed: check the installed seed against its lock (mir/boot/SEED.md).
#
# Run on the build host:
#   bash mir/boot/seed/verify.sh [--seed DIR] [--lock FILE]
#
# The lock defaults to DIR/seed.lock; give the committed mir/boot/seed.lock to
# check the seed against the repository. Recomputes the identity from the
# lock's own lines, then every file and link record from the seed, and exits
# 1 at the first difference, naming it. Reads only.
set -euo pipefail
shopt -s inherit_errexit

seed_root=/home/fable/mir/seed
lock=""
here=$(cd "$(dirname "$0")" && pwd -P)

fail() { printf 'verify.sh: %s\n' "$*" >&2; exit 1; }

while [ $# -gt 0 ]; do
    case $1 in
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        --lock) [ $# -ge 2 ] || fail "--lock needs a file"; lock=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done
[ -n "$lock" ] || lock=$seed_root/seed.lock
[ -f "$lock" ] || fail "no lock at $lock"
[ -f "$here/lock.sh" ] || fail "lock.sh is not beside verify.sh"

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

# The identity: the last line, the only one of its kind, the SHA-256 of every
# line before it with the date line removed.
[ "$(head -n 1 -- "$lock")" = "seed 1" ] || fail "$lock does not begin with 'seed 1'"
[ "$(grep -c '^identity ' -- "$lock")" -eq 1 ] || fail "$lock must hold exactly one identity record"
last=$(tail -n 1 -- "$lock")
case $last in identity\ *) ;; *) fail "$lock does not end with its identity record" ;; esac
stated=${last#identity }
sed '$d' -- "$lock" | grep -v '^date ' > "$work/body" || true
computed=$(sha256sum < "$work/body" | cut -c 1-64)
[ "$computed" = "$stated" ] || fail "identity differs: the lock states $stated, its lines give $computed"

# The file and link records, recomputed from the seed in the same order.
grep -E '^(file|symlink) ' -- "$lock" > "$work/expected" || fail "$lock holds no file or symlink records"
bash "$here/lock.sh" --seed "$seed_root" --records > "$work/found"

if ! cmp -s "$work/expected" "$work/found"; then
    LC_ALL=C awk '
        function key(line,    f) { split(line, f, " "); return f[1] == "file" ? f[4] : f[2] }
        NR == FNR { want[NR] = $0; n = NR; next }
        {
            m = FNR
            if (m > n) { print "not in the lock: " $0; done = 1; exit }
            if ($0 != want[m]) {
                a = key(want[m]); b = key($0)
                if (a == b) print "differs: the lock has \"" want[m] "\", the seed has \"" $0 "\""
                else if (a < b) print "missing from the seed: " want[m]
                else print "not in the lock: " $0
                done = 1
                exit
            }
        }
        END { if (!done && m < n) print "missing from the seed: " want[m + 1] }
    ' "$work/expected" "$work/found" > "$work/difference"
    [ -s "$work/difference" ] || printf 'the record lists differ\n' > "$work/difference"
    fail "$(head -n 1 "$work/difference")"
fi

printf 'verify.sh: %s matches %s (identity %s, %s records)\n' \
    "$seed_root" "$lock" "$stated" "$(grep -c '^' "$work/expected")"
