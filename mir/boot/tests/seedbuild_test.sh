#!/usr/bin/env bash
# MIR.Boot: tests of seedbuild for classes of fault (mir/boot/MANIFEST.md).
#
# Run on the build host, under slot, by the integrator:
#   bash mir/boot/tests/seedbuild_test.sh <work-dir>
#
# <work-dir> must not exist; everything is made inside it and nothing else is
# touched. The seed is $MIR_SEED (default $HOME/mir/seed); the lock is the
# tree's mir/boot/seed.lock. Prints one line per check and exits non-zero if
# any check fails.
#
# The classes checked:
#   - every error class of section 4 is reported by its stable name for a
#     manifest or root made to provoke it (fixtures/errors.txt), except
#     `cycle` and `tool-depends-on-user`, which the other rules make
#     unreachable (reported as such);
#   - an include outside the declared inheritance fails to compile, and a
#     `..` climb out of a view fails with `outside-view`;
#   - two clean builds in different roots and output roots, at 1 and 8 jobs,
#     give identical logs, identical store keys and byte-identical archives,
#     images and libraries;
#   - a changed header recompiles exactly the sources whose view holds it;
#   - epochs change exactly for the modules whose closure holds a changed file;
#   - the generator path builds, runs and links;
#   - tests run with MIR_TEST_DATA and MIR_TEST_TMP and report per test.
set -euo pipefail

[ $# -eq 1 ] || { printf 'usage: seedbuild_test.sh <work-dir>\n' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo=$(cd -- "$here/../../.." && pwd -P)
fixtures=$here/fixtures
lock=$repo/mir/boot/seed.lock
work=$1
[ ! -e "$work" ] || { printf 'seedbuild_test.sh: %s exists\n' "$work" >&2; exit 2; }
mkdir -p -- "$work"
work=$(cd -- "$work" && pwd -P)

bash "$repo/mir/boot/seedbuild.sh" "$work/bin"
sb=$work/bin/seedbuild

failures=0
pass() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; failures=$((failures + 1)); }

# make_root <root> <fixture>...: a source root holding the seed lock and the
# fixtures' mir/ trees overlaid in order.
make_root() {
    local root=$1 fixture
    shift
    mkdir -p -- "$root/mir/boot"
    cp -- "$lock" "$root/mir/boot/seed.lock"
    for fixture in "$@"; do
        cp -R -- "$fixtures/$fixture/mir/." "$root/mir/"
    done
}

# run_seedbuild <log> <root> <out> <arguments...>: runs seedbuild, keeps its
# combined output in <log>, prints its exit status.
run_seedbuild() {
    local log=$1 root=$2 out=$3 status=0
    shift 3
    "$sb" "$@" --root "$root" --out "$out" > "$log" 2>&1 || status=$?
    printf '%s' "$status"
}

# names_error <log> <name>: the log reports <name> as a token.
names_error() {
    grep -Eq "(^|[ :])$2([ :]|\$)" "$1"
}

# ---------------------------------------------------------------------------
# Error classes.

case_root() {
    local name=$1 root=$2 out=$3 core=$2/mir/core
    case $name in
        manifest-missing)
            ;;
        limit)
            awk 'BEGIN { print "program core"; for (i = 0; i < 30000; i += 1) print "# padding padding padding padding padding padding" }' \
                > "$core/mir.manifest"
            ;;
        byte-order-mark)
            printf '\xef\xbb\xbfprogram core\nmodule a\nheader include/mir/core/a.hpp\n' > "$core/mir.manifest"
            ;;
        bad-utf8)
            printf 'program core\n# \xff\nmodule a\nheader include/mir/core/a.hpp\n' > "$core/mir.manifest"
            ;;
        bad-byte)
            printf 'program core\r\nmodule a\nheader include/mir/core/a.hpp\n' > "$core/mir.manifest"
            ;;
        missing-final-lf)
            printf 'program core\nmodule a\nheader include/mir/core/a.hpp' > "$core/mir.manifest"
            ;;
        parent-program-invalid)
            printf 'program core\nmodul a\n' > "$core/mir.manifest"
            mkdir -p -- "$root/mir/order/include/mir/order"
            printf 'int order_m();\n' > "$root/mir/order/include/mir/order/m.hpp"
            printf 'program order\nmodule m\nheader include/mir/order/m.hpp\nparent core.a\n' \
                > "$root/mir/order/mir.manifest"
            ;;
        path-not-regular)
            mkdir -p -- "$core/src/folder.cpp"
            ;;
        path-through-link)
            ln -s src "$core/linked"
            ;;
        path-case-collision)
            cp -- "$core/src/a.cpp" "$core/src/A.cpp"
            ;;
        compile-failed|outside-view)
            rm -rf -- "$root/mir/core"
            make_root "$root" outside
            ;;
        generate-failed|generate-output-missing|generate-output-extra)
            rm -rf -- "$root/mir/core"
            make_root "$root" gen
            case $name in
                generate-failed) printf 'fail\n' > "$root/mir/core/tables.txt" ;;
                generate-output-missing) printf 'missing\n' > "$root/mir/core/tables.txt" ;;
                generate-output-extra) printf 'extra\n' > "$root/mir/core/tables.txt" ;;
            esac
            ;;
        archive-failed)
            mkdir -p -- "$out/x86_64-linux/lib/core/a.a.new/blocker"
            ;;
        import-library-failed)
            printf 'this is not a module-definition file\n' > "$core/bad.def"
            ;;
    esac
}

errors_dir=$work/errors
mkdir -p -- "$errors_dir"
# Split errors.txt into one body file per case and one list of openers.
awk -v dir="$errors_dir" '
    /^#/ && body == "" { next }
    /^== / {
        name = $2
        body = dir "/" name ".manifest"
        printf "" > body
        line = $0
        sub(/^== /, "", line)
        print line > (dir "/cases")
        next
    }
    body != "" { print >> body }
' "$fixtures/errors.txt"

while read -r name expected command arguments; do
    root=$errors_dir/$name/root
    out=$errors_dir/$name/out
    make_root "$root" base
    if [ -s "$errors_dir/$name.manifest" ]; then
        cp -- "$errors_dir/$name.manifest" "$root/mir/core/mir.manifest"
    fi
    case_root "$name" "$root" "$out"
    read -r -a words <<< "$arguments"
    log=$errors_dir/$name.log
    status=$(run_seedbuild "$log" "$root" "$out" "$command" "${words[@]}")
    if [ "$status" = "$expected" ] && names_error "$log" "$name"; then
        pass "error $name"
    else
        fail "error $name (exit $status, expected $expected; log $log)"
    fi
done < "$errors_dir/cases"

for name in cycle tool-depends-on-user; do
    printf 'skip  error %s: unreachable when the other rules hold (MANIFEST.md 3.1)\n' "$name"
done

# The two compile faults of the outside fixture, by source.
log=$errors_dir/compile-failed.log
if grep -q '^compile-failed core.x core/src/x.cpp$' "$log"; then
    pass "an include outside the declared inheritance fails to compile"
else
    fail "an include outside the declared inheritance fails to compile (log $log)"
fi
if grep -q '^outside-view core.y core/src/y.cpp ' "$log"; then
    pass "a .. climb out of the view fails with outside-view"
else
    fail "a .. climb out of the view fails with outside-view (log $log)"
fi

# ---------------------------------------------------------------------------
# Determinism: different roots, output roots and job counts.

det=$work/determinism
make_root "$det/one/root" base
make_root "$det/two/a/longer/root" base
s1=$(run_seedbuild "$det/one.log" "$det/one/root" "$det/one/out" build core --jobs 1 --clean)
s2=$(run_seedbuild "$det/two.log" "$det/two/a/longer/root" "$det/elsewhere/out" build core --jobs 8 --clean)
if [ "$s1" = 0 ] && [ "$s2" = 0 ]; then
    pass "clean builds of the base fixture succeed"
else
    fail "clean builds of the base fixture succeed (exits $s1 and $s2; logs $det/one.log $det/two.log)"
fi
if cmp -s "$det/one.log" "$det/two.log"; then
    pass "the log is identical across roots and job counts"
else
    fail "the log is identical across roots and job counts"
fi
( cd "$det/one/out/store" && find . -type f | LC_ALL=C sort ) > "$det/one.keys"
( cd "$det/elsewhere/out/store" && find . -type f | LC_ALL=C sort ) > "$det/two.keys"
if cmp -s "$det/one.keys" "$det/two.keys"; then
    pass "object keys are independent of the roots"
else
    fail "object keys are independent of the roots"
fi
( cd "$det/one/out/x86_64-linux" && find lib test bin -type f ! -path '*/data/*' | LC_ALL=C sort ) > "$det/one.outputs"
( cd "$det/elsewhere/out/x86_64-linux" && find lib test bin -type f ! -path '*/data/*' | LC_ALL=C sort ) > "$det/two.outputs"
identical=1
if ! cmp -s "$det/one.outputs" "$det/two.outputs" || [ ! -s "$det/one.outputs" ]; then
    identical=0
fi
while read -r file; do
    cmp -s "$det/one/out/x86_64-linux/$file" "$det/elsewhere/out/x86_64-linux/$file" || identical=0
done < "$det/one.outputs"
if [ "$identical" = 1 ]; then
    pass "archives, libraries and images are byte-identical ($(wc -l < "$det/one.outputs") files)"
else
    fail "archives, libraries and images are byte-identical"
fi

# ---------------------------------------------------------------------------
# Reuse: a changed header recompiles exactly the sources whose view holds it.

reuse=$work/reuse
make_root "$reuse/root" base
run_seedbuild "$reuse/first.log" "$reuse/root" "$reuse/out" build core --jobs 4 > /dev/null
run_seedbuild "$reuse/again.log" "$reuse/root" "$reuse/out" build core --jobs 4 > /dev/null
if grep -q '^compiled ' "$reuse/again.log"; then
    fail "an unchanged rebuild compiles nothing (log $reuse/again.log)"
else
    pass "an unchanged rebuild compiles nothing"
fi
printf '// changed\n' >> "$reuse/root/mir/core/include/mir/core/c.hpp"
run_seedbuild "$reuse/changed.log" "$reuse/root" "$reuse/out" build core --jobs 4 > /dev/null
grep '^compiled ' "$reuse/changed.log" | LC_ALL=C sort > "$reuse/compiled"
printf '%s\n' 'compiled core.c core/src/c.cpp' 'compiled core.core core/tools/main.cpp' \
    'compiled core.t core/tests/t.cpp' | LC_ALL=C sort > "$reuse/expected"
if cmp -s "$reuse/compiled" "$reuse/expected"; then
    pass "a changed header recompiles exactly the sources whose view holds it"
else
    fail "a changed header recompiles exactly the sources whose view holds it (got $(tr '\n' ';' < "$reuse/compiled"))"
fi

# ---------------------------------------------------------------------------
# Epochs change exactly for the modules whose closure holds a changed file.

epochs=$work/epochs
make_root "$epochs/root" base
run_seedbuild "$epochs/before.log" "$epochs/root" "$epochs/out" epochs core > /dev/null
printf '// changed\n' >> "$epochs/root/mir/core/include/mir/core/c.hpp"
run_seedbuild "$epochs/c.log" "$epochs/root" "$epochs/out" epochs core > /dev/null
printf '// changed\n' >> "$epochs/root/mir/core/include/mir/core/a.hpp"
run_seedbuild "$epochs/a.log" "$epochs/root" "$epochs/out" epochs core > /dev/null
changed_modules() {
    paste -d ' ' "$1" "$2" | awk '$3 != $6 { print $2 }' | tr '\n' ' '
}
if [ "$(wc -l < "$epochs/before.log")" -eq 3 ] && [ "$(changed_modules "$epochs/before.log" "$epochs/c.log")" = "core.c " ]; then
    pass "a change to c.hpp changes the epoch of core.c alone"
else
    fail "a change to c.hpp changes the epoch of core.c alone (logs in $epochs)"
fi
if [ "$(changed_modules "$epochs/c.log" "$epochs/a.log")" = "core.a core.b " ]; then
    pass "a change to a.hpp changes the epochs of core.a and core.b alone"
else
    fail "a change to a.hpp changes the epochs of core.a and core.b alone (logs in $epochs)"
fi

# ---------------------------------------------------------------------------
# Generators and tests.

generated=$work/generated
make_root "$generated/root" gen
status=$(run_seedbuild "$generated/test.log" "$generated/root" "$generated/out" test core --jobs 2)
if [ "$status" = 0 ] && grep -q '^generated core.g 1$' "$generated/test.log" && grep -q '^test core.g_test passed$' "$generated/test.log"; then
    pass "a generator builds, runs, and its outputs compile into a passing test"
else
    fail "a generator builds, runs, and its outputs compile into a passing test (log $generated/test.log)"
fi

tested=$work/tested
make_root "$tested/root" base
status=$(run_seedbuild "$tested/test.log" "$tested/root" "$tested/out" test core)
if [ "$status" = 0 ] && grep -q '^test core.t passed$' "$tested/test.log" \
    && [ -f "$tested/out/x86_64-linux/test/core/t/data/tests/data/d.txt" ] \
    && [ ! -e "$tested/out/x86_64-linux/tmp/core.t" ]; then
    pass "a test runs with its data copied and its scratch folder removed after passing"
else
    fail "a test runs with its data copied and its scratch folder removed after passing (log $tested/test.log)"
fi
if [ -f "$errors_dir/test-failed/out/x86_64-linux/tmp/core.f" ] || [ -d "$errors_dir/test-failed/out/x86_64-linux/tmp/core.f" ]; then
    pass "a failing test keeps its scratch folder"
else
    fail "a failing test keeps its scratch folder"
fi

if [ "$failures" -ne 0 ]; then
    printf '%d checks failed\n' "$failures"
    exit 1
fi
printf 'all checks passed\n'
