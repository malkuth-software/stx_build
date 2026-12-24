#!/usr/bin/env bash
# MIR.Boot: tests of seedbuild for classes of fault (mir/boot/MANIFEST.md).
#
# Run on the build host, under slot, by the integrator:
#   bash mir/boot/tests/seedbuild_test.sh <work-dir>
#
# <work-dir> must not exist; everything is made inside it and nothing else is
# touched. The seed is $MIR_SEED (default $HOME/mir/seed), whose seed.lock is
# the compiler lock. Prints one line per check and exits non-zero if any check
# fails.
#
# The classes checked:
#   - every error class of section 4 is reported by its stable name for a
#     manifest or root made to provoke it (fixtures/errors.txt), except
#     `tool-depends-on-user`, which the other rules make unreachable; `cycle`
#     is provoked across two programs under a test-only --table;
#   - an include outside the declared inheritance fails to compile, and a
#     `..` climb out of a view fails with `outside-view`;
#   - two clean builds in different roots and output roots, at 1 and 8 jobs,
#     give identical logs, identical store keys and byte-identical archives,
#     images and libraries;
#   - a changed header recompiles exactly the sources whose view holds it;
#   - epochs change exactly for the modules whose closure holds a changed file;
#   - a program builds against its parents from --parents and records them;
#   - C++ compiles for macOS, Windows and AArch64 Linux, whose words differ;
#   - the generator path builds, runs and links;
#   - tests run with their variables, --env and --regenerate, and report per
#     test;
#   - the policy table gives every mir-program compile exactly the words
#     seedbuild v2 gave (the dialect words, per target, language and
#     instrumentation), and the package rows give STXlib's transcribed words;
#     with SEEDBUILD_PREVIOUS naming an earlier seedbuild binary, a build of
#     the base fixture by both gives the same log and the same object keys,
#     which hash every compile word.
set -euo pipefail

[ $# -eq 1 ] || { printf 'usage: seedbuild_test.sh <work-dir>\n' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo=$(cd -- "$here/../../.." && pwd -P)
fixtures=$here/fixtures
work=$1
[ ! -e "$work" ] || { printf 'seedbuild_test.sh: %s exists\n' "$work" >&2; exit 2; }
mkdir -p -- "$work"
work=$(cd -- "$work" && pwd -P)

bash "$repo/mir/boot/seedbuild.sh" "$work/bin"
sb=$work/bin/seedbuild

failures=0
pass() { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; failures=$((failures + 1)); }

# make_root <root> <fixture>...: a source root holding the fixtures' mir/
# trees overlaid in order.
make_root() {
    local root=$1 fixture
    shift
    mkdir -p -- "$root/mir"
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
        parents-missing)
            rm -rf -- "$root/mir/core"
            make_root "$root" order
            make_root "$root/../parents" base
            ;;
        cycle)
            rm -rf -- "$root/mir/core"
            make_root "$root" cycle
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

# The parents options of a case.
case_options() {
    local name=$1 root=$2
    case $name in
        parents-missing) printf '%s\n' --parents "$root/../parents" ;;
        cycle) printf '%s\n' --parents-from-root --table "$fixtures/cycle/table" ;;
        *) printf '%s\n' --parents-from-root ;;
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
    mapfile -t options < <(case_options "$name" "$root")
    log=$errors_dir/$name.log
    status=$(run_seedbuild "$log" "$root" "$out" "$command" "${words[@]}" "${options[@]}")
    if [ "$status" = "$expected" ] && names_error "$log" "$name"; then
        pass "error $name"
    else
        fail "error $name (exit $status, expected $expected; log $log)"
    fi
done < "$errors_dir/cases"

printf 'skip  error tool-depends-on-user: unreachable when the other rules hold (MANIFEST.md 3.1)\n'

if grep -q 'cycle: core.a order.b$' "$errors_dir/cycle.log"; then
    pass "a cycle across programs is reported with its modules"
else
    fail "a cycle across programs is reported with its modules (log $errors_dir/cycle.log)"
fi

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
s1=$(run_seedbuild "$det/one.log" "$det/one/root" "$det/one/out" build core --jobs 1 --clean --parents-from-root)
s2=$(run_seedbuild "$det/two.log" "$det/two/a/longer/root" "$det/elsewhere/out" build core --jobs 8 --clean --parents-from-root)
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
( cd "$det/one/out/x86_64-linux" && find lib test bin BUILD -type f ! -path '*/data/*' | LC_ALL=C sort ) > "$det/one.outputs"
( cd "$det/elsewhere/out/x86_64-linux" && find lib test bin BUILD -type f ! -path '*/data/*' | LC_ALL=C sort ) > "$det/two.outputs"
identical=1
if ! cmp -s "$det/one.outputs" "$det/two.outputs" || [ ! -s "$det/one.outputs" ]; then
    identical=0
fi
while read -r file; do
    cmp -s "$det/one/out/x86_64-linux/$file" "$det/elsewhere/out/x86_64-linux/$file" || identical=0
done < "$det/one.outputs"
if [ "$identical" = 1 ]; then
    pass "archives, libraries, images and BUILD are byte-identical ($(wc -l < "$det/one.outputs") files)"
else
    fail "archives, libraries, images and BUILD are byte-identical"
fi

# ---------------------------------------------------------------------------
# Reuse: a changed header recompiles exactly the sources whose view holds it.

reuse=$work/reuse
make_root "$reuse/root" base
run_seedbuild "$reuse/first.log" "$reuse/root" "$reuse/out" build core --jobs 4 --parents-from-root > /dev/null
run_seedbuild "$reuse/again.log" "$reuse/root" "$reuse/out" build core --jobs 4 --parents-from-root > /dev/null
if grep -q '^compiled ' "$reuse/again.log"; then
    fail "an unchanged rebuild compiles nothing (log $reuse/again.log)"
else
    pass "an unchanged rebuild compiles nothing"
fi
printf '// changed\n' >> "$reuse/root/mir/core/include/mir/core/c.hpp"
run_seedbuild "$reuse/changed.log" "$reuse/root" "$reuse/out" build core --jobs 4 --parents-from-root > /dev/null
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
run_seedbuild "$epochs/before.log" "$epochs/root" "$epochs/out" epochs core --parents-from-root > /dev/null
printf '// changed\n' >> "$epochs/root/mir/core/include/mir/core/c.hpp"
run_seedbuild "$epochs/c.log" "$epochs/root" "$epochs/out" epochs core --parents-from-root > /dev/null
printf '// changed\n' >> "$epochs/root/mir/core/include/mir/core/a.hpp"
run_seedbuild "$epochs/a.log" "$epochs/root" "$epochs/out" epochs core --parents-from-root > /dev/null
changed_modules() {
    paste -d ' ' "$1" "$2" | awk '$1 == "epoch" && $3 != $6 { print $2 }' | tr '\n' ' '
}
if [ "$(head -n 1 "$epochs/before.log")" = "parents root" ] && [ "$(wc -l < "$epochs/before.log")" -eq 4 ] \
    && [ "$(changed_modules "$epochs/before.log" "$epochs/c.log")" = "core.c " ]; then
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
# Parents from --parents, recorded in BUILD and epochs.

parents=$work/parents
make_root "$parents/main" base
printf '0123abcd\n' > "$parents/main/MAIN"
make_root "$parents/root" order
status=$(run_seedbuild "$parents/build.log" "$parents/root" "$parents/out" build order --parents "$parents/main")
run_seedbuild "$parents/epochs.log" "$parents/root" "$parents/out" epochs order --parents "$parents/main" > /dev/null
if [ "$status" = 0 ] && [ "$(cat "$parents/out/x86_64-linux/BUILD" 2> /dev/null)" = "parents 0123abcd" ] \
    && [ "$(head -n 1 "$parents/epochs.log")" = "parents 0123abcd" ] && grep -q '^epoch core.c ' "$parents/epochs.log"; then
    pass "a program builds against --parents and records their commit"
else
    fail "a program builds against --parents and records their commit (logs in $parents)"
fi

# ---------------------------------------------------------------------------
# Targets whose compile words differ: macOS and Windows (no -nostdinc++ on
# Windows) and AArch64 Linux (-ffixed-x18).

targets=$work/targets
make_root "$targets/root" base
for target in x86_64-macos aarch64-macos x86_64-windows aarch64-windows; do
    status=$(run_seedbuild "$targets/$target.log" "$targets/root" "$targets/out" build core.c --target "$target" --parents-from-root)
    if [ "$status" = 0 ] && [ -f "$targets/out/$target/lib/core/c.a" ]; then
        pass "C++ compiles and archives for $target"
    else
        fail "C++ compiles and archives for $target (log $targets/$target.log)"
    fi
done
status=$(run_seedbuild "$targets/aarch64-linux.log" "$targets/root" "$targets/out" build core.a core.b core.c --target aarch64-linux --parents-from-root)
if [ "$status" = 0 ] && [ -f "$targets/out/aarch64-linux/lib/core/b.a" ]; then
    pass "C++ compiles and archives for aarch64-linux"
else
    fail "C++ compiles and archives for aarch64-linux (log $targets/aarch64-linux.log)"
fi

# ---------------------------------------------------------------------------
# Generators and tests.

generated=$work/generated
make_root "$generated/root" gen
status=$(run_seedbuild "$generated/test.log" "$generated/root" "$generated/out" test core --jobs 2 --parents-from-root)
if [ "$status" = 0 ] && grep -q '^generated core.g 1$' "$generated/test.log" && grep -q '^test core.g_test passed$' "$generated/test.log" \
    && [ -L "$generated/out/gen/core/include/mir/core/table.hpp" ] && [ -L "$generated/out/gen/core/g/table.cpp" ]; then
    pass "a generator builds, runs, places its outputs under OUT/gen/, and they compile into a passing test"
else
    fail "a generator builds, runs, places its outputs under OUT/gen/, and they compile into a passing test (log $generated/test.log)"
fi

tested=$work/tested
make_root "$tested/root" base
status=$(run_seedbuild "$tested/test.log" "$tested/root" "$tested/out" test core --parents-from-root)
if [ "$status" = 0 ] && grep -q '^test core.t passed$' "$tested/test.log" \
    && [ -f "$tested/out/x86_64-linux/test/core/t/data/tests/data/d.txt" ] \
    && [ ! -e "$tested/out/x86_64-linux/tmp/core.t" ]; then
    pass "a test runs with its variables and data, and its scratch folder is removed after passing"
else
    fail "a test runs with its variables and data, and its scratch folder is removed after passing (log $tested/test.log)"
fi
status=$(run_seedbuild "$tested/env.log" "$tested/root" "$tested/out" test core --env MIR_SEEDBUILD_FAIL=1 --parents-from-root)
if [ "$status" = 1 ] && grep -q 'exit status 3' "$tested/env.log"; then
    pass "--env reaches the test's environment"
else
    fail "--env reaches the test's environment (log $tested/env.log)"
fi
status=$(run_seedbuild "$tested/regenerate.log" "$tested/root" "$tested/out" test core --regenerate --parents-from-root)
if [ "$status" = 1 ] && grep -q 'exit status 4' "$tested/regenerate.log"; then
    pass "--regenerate reaches the test's arguments"
else
    fail "--regenerate reaches the test's arguments (log $tested/regenerate.log)"
fi
if [ -d "$errors_dir/test-failed/out/x86_64-linux/tmp/core.f" ]; then
    pass "a failing test keeps its scratch folder"
else
    fail "a failing test keeps its scratch folder"
fi

# ---------------------------------------------------------------------------
# The policy table (MANIFEST.md 3.3).

policy=$work/policy
mkdir -p -- "$policy"
# What seedbuild v2 gave a mir-program compile, by phase, outside the lock's
# words: the dialect's language words, -ffixed-x18 on AArch64, the
# optimization, and the sanitizer words.
v2_words() {
    local language=$1 instrument=$2 target=$3 words=""
    case $language in
        cpp)
            words="-std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc"
            case $target in *-windows) ;; *) words="$words -nostdinc++" ;; esac
            words="$words -ffp-contract=off -fno-fast-math -fvisibility=hidden" ;;
        c) words="-std=c11 -nostdinc -ffp-contract=off -fno-fast-math -fvisibility=hidden" ;;
        asm) words="-nostdinc" ;;
    esac
    printf 'language %s\n' "$words"
    if [ "$language" != asm ] && [ "${target%%-*}" = aarch64 ]; then
        printf 'target -ffixed-x18\n'
    else
        printf 'target\n'
    fi
    if [ "$language" = asm ]; then
        printf 'optimization\n'
    elif [ "$instrument" = none ]; then
        printf 'optimization -O2\n'
    else
        printf 'optimization -O1 -g\n'
    fi
    if [ "$instrument" = none ]; then
        printf 'instrument\n'
    elif [ "$language" = asm ]; then
        printf 'instrument -DMIR_SANITIZE=1\n'
    else
        printf 'instrument -fsanitize=address,undefined -fno-sanitize-recover=all -DMIR_SANITIZE=1\n'
    fi
}
policy_same=1
for target in x86_64-linux aarch64-linux x86_64-macos aarch64-macos x86_64-windows aarch64-windows; do
    for language in cpp c asm; do
        for instrument in none address_undefined; do
            v2_words "$language" "$instrument" "$target" > "$policy/expected"
            "$sb" policy --kind mir-program --rules ordinary --exceptions false --instrument "$instrument" \
                --language "$language" --target "$target" > "$policy/got" 2>&1 || policy_same=0
            if ! cmp -s "$policy/expected" "$policy/got"; then
                policy_same=0
                printf '  differs: %s %s %s\n' "$target" "$language" "$instrument"
            fi
        done
    done
done
if [ "$policy_same" = 1 ]; then
    pass "the policy table gives every mir-program compile seedbuild v2's words"
else
    fail "the policy table gives every mir-program compile seedbuild v2's words"
fi
printf '%s\n' \
    'language -std=c++20 -ffp-contract=off -fno-fast-math -fno-math-errno -fstack-protector-strong -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wthread-safety -Werror=thread-safety -Werror=dangling -fvisibility=hidden -fvisibility-inlines-hidden -fPIC -fno-exceptions' \
    'target' 'optimization -O2' 'instrument' > "$policy/house_expected"
"$sb" policy --kind package --rules house --exceptions false --instrument none --language cpp \
    --target x86_64-linux > "$policy/house_got" 2>&1 || true
if cmp -s "$policy/house_expected" "$policy/house_got"; then
    pass "a house, exceptions-off, uninstrumented x86_64-linux C++ compile takes STXlib's transcribed words"
else
    fail "a house, exceptions-off, uninstrumented x86_64-linux C++ compile takes STXlib's transcribed words (got $(tr '\n' '|' < "$policy/house_got"))"
fi
"$sb" policy --kind package --rules house --exceptions false --instrument address_undefined --language cpp \
    --target aarch64-windows > "$policy/frame_got" 2>&1 || true
if grep -q '^target -ffixed-x18 -fno-omit-frame-pointer$' "$policy/frame_got" \
    && ! grep -q -- '-fPIC' "$policy/frame_got"; then
    pass "the frame pointer follows instrument and the target, and PE takes no -fPIC"
else
    fail "the frame pointer follows instrument and the target, and PE takes no -fPIC (got $(tr '\n' '|' < "$policy/frame_got"))"
fi
if [ -n "${SEEDBUILD_PREVIOUS:-}" ]; then
    make_root "$policy/root" base
    "$SEEDBUILD_PREVIOUS" build core --clean --parents-from-root --root "$policy/root" --out "$policy/previous" \
        > "$policy/previous.log" 2>&1 || true
    "$sb" build core --clean --parents-from-root --root "$policy/root" --out "$policy/current" \
        > "$policy/current.log" 2>&1 || true
    ( cd "$policy/previous/store" && find . -type f | LC_ALL=C sort ) > "$policy/previous.keys"
    ( cd "$policy/current/store" && find . -type f | LC_ALL=C sort ) > "$policy/current.keys"
    if cmp -s "$policy/previous.log" "$policy/current.log" && cmp -s "$policy/previous.keys" "$policy/current.keys" \
        && [ -s "$policy/current.keys" ]; then
        pass "a build by the previous seedbuild and by this one gives the same log and object keys"
    else
        fail "a build by the previous seedbuild and by this one gives the same log and object keys (in $policy)"
    fi
else
    printf 'skip  the comparison with an earlier seedbuild: set SEEDBUILD_PREVIOUS to its binary\n'
fi

if [ "$failures" -ne 0 ]; then
    printf '%d checks failed\n' "$failures"
    exit 1
fi
printf 'all checks passed\n'
