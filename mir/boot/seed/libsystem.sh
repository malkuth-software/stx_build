#!/usr/bin/env bash
# MIR.Boot seed: the text-based stubs of libSystem for macOS (mir/boot/SEED.md).
#
# Run on the build host as the yard's user, by runtimes.sh before it writes
# the lock, or alone (then run lock.sh after it):
#   bash mir/boot/seed/libsystem.sh --stxlib DIR [--commit C] [--seed DIR]
#
# Writes <seed>/macos/x86_64/libSystem.tbd and <seed>/macos/arm64/libSystem.tbd,
# TAPI version 4 text stubs of /usr/lib/libSystem.B.dylib, replacing
# <seed>/macos/ as a whole. The inputs are read from the STXlib repository DIR
# at commit C (default the pinned 0b2c5d50), never from its working tree:
# src/hosted/macos/api/install_names.json and every header under
# src/hosted/macos/api/include/.
#
# The symbols of each stub are derived mechanically, never listed by hand:
# 1. Every header under include/ is preprocessed together by the seed's
#    clang++ for <arch>-apple-macos13 as Objective-C++, the widest language
#    the headers serve (GUI.Forms' macOS adapter), which resolves the
#    architecture's conditions and keeps the declarations guarded for
#    Objective-C. Only the preprocessor runs.
# 2. Every file-scope extern declaration of the result gives one symbol: its
#    __asm__ label when it has one, else the Mach-O name of the declared
#    identifier (an underscore before it). The headers are generated with one
#    declaration per line; a declaration of another shape is refused.
# 3. install_names.json maps each symbol to the library that exports it on
#    that architecture. A declared symbol it does not map is a refusal: the
#    two inputs must agree. The stub exports the declared symbols mapped to
#    /usr/lib/libSystem.B.dylib.
# 4. Added are the C runtime symbols a -nostdlib Mach-O link of a C++ program
#    needs, which no header declares, from two sources: the libSystem
#    symbols install_names.json records that no declaration names (STXlib's
#    record of what the compiler, libc++ and libc++abi reference: the C++
#    atexit and thread-exit hooks, the thread-local bootstrap, the stack
#    protector, the Blocks runtime and the like), and the fixed list below of
#    what the linker and the compiler reference themselves: dyld_stub_binder,
#    ___chkstk_darwin, __tlv_bootstrap, ___stack_chk_fail,
#    ___stack_chk_guard, _strlen, and the memory functions the compiler emits
#    calls to (_memcpy, _memmove, _memset, _memcmp, _bcmp, _bzero, ___bzero,
#    _memset_pattern4, _memset_pattern8, _memset_pattern16).
# The install name and the versions are install_names.json's entry for
# /usr/lib/libSystem.B.dylib. install_names.json records every libSystem
# symbol against libSystem.B.dylib itself and no re-exported library, so the
# stub re-exports nothing. The STXlib commit and the SHA-256 of every input
# file are written into each stub as comments after its first line, which
# must stay "--- !tapi-tbd" for the linker to know the file.
#
# Reads the seed and the STXlib repository; writes only <seed>/macos/. The
# seed directory is made writable for the write and restored to its former
# state. A failure leaves <seed>/macos/ absent or as it was, and names its
# cause.
set -euo pipefail
shopt -s inherit_errexit
umask 022

seed_root=/home/fable/mir/seed
stxlib=""
commit=0b2c5d509663c618682bf92ae175ec827aecf1ff
readonly api=src/hosted/macos/api
readonly install_name=/usr/lib/libSystem.B.dylib
# Architectures: the stub's directory and TAPI target, and the compiler target.
readonly archs=(x86_64 arm64)
declare -A tapi_target=([x86_64]=x86_64-macos [arm64]=arm64-macos)
declare -A clang_target=([x86_64]=x86_64-apple-macos13 [arm64]=aarch64-apple-macos13)
readonly runtime_symbols=(dyld_stub_binder ___chkstk_darwin __tlv_bootstrap ___stack_chk_fail ___stack_chk_guard
    _strlen _memcpy _memmove _memset _memcmp _bcmp _bzero ___bzero
    _memset_pattern4 _memset_pattern8 _memset_pattern16)

fail() { printf 'libsystem.sh: %s\n' "$*" >&2; exit 1; }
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
for tool in git tar python3 sha256sum; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool; nothing written"
done
[ -x "$seed_root/bin/clang++" ] || fail "no seed at $seed_root; nothing written"
full_commit=$(git -C "$stxlib" rev-parse --verify --quiet "$commit^{commit}") \
    || fail "$stxlib has no commit $commit; nothing written"

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

# ---------------------------------------------------------------------------
# The inputs, at the commit.

step "reading $api from STXlib $full_commit"
mkdir -p -- "$work/stxlib"
git -C "$stxlib" archive "$full_commit" -- "$api/install_names.json" "$api/include" | tar -x -C "$work/stxlib" \
    || fail "cannot read $api at $full_commit; nothing written"
[ -f "$work/stxlib/$api/install_names.json" ] || fail "$api/install_names.json is absent at $full_commit; nothing written"
(cd -- "$work/stxlib" && find "$api/include" -type f -name '*.h' | LC_ALL=C sort) > "$work/headers"
[ -s "$work/headers" ] || fail "no header under $api/include at $full_commit; nothing written"
(cd -- "$work/stxlib" && { printf '%s\n' "$api/install_names.json"; cat "$work/headers"; } \
    | while IFS= read -r file; do printf 'sha256 %s %s\n' "$(sha256sum < "$file" | cut -c 1-64)" "$file"; done) \
    > "$work/input-digests"

# One translation unit including every header, in byte order of path.
while IFS= read -r header; do
    printf '#include "%s"\n' "$work/stxlib/$header"
done < "$work/headers" > "$work/all.cpp"

# ---------------------------------------------------------------------------
# The declared symbols, per architecture.

extract_py='
import re, sys
text_path, out_path = sys.argv[1], sys.argv[2]
symbols = set()
bad = []
for line in open(text_path, encoding="utf-8"):
    s = line.strip()
    if s.startswith("extern \"C\""):
        s = s[len("extern \"C\""):].strip()
        if s in ("{", ""):
            continue
        s = "extern " + s
    if not s.startswith("extern "):
        continue
    if not s.endswith(";"):
        bad.append(s)
        continue
    label = re.search(r"__asm__\(\"([^\"]+)\"\)", s)
    if label:
        symbols.add(label.group(1))
        continue
    if s.startswith("extern __typeof__("):
        name = re.search(r"\)\s*([A-Za-z_]\w*)\s*;$", s)
    elif "(" in s:
        name = re.search(r"([A-Za-z_]\w*)\s*$", s[: s.index("(")])
    else:
        body = re.sub(r"\[[^\]]*\]", "", s[:-1])
        if "," in body:
            bad.append(s)
            continue
        name = re.search(r"([A-Za-z_]\w*)\s*$", body)
    if not name:
        bad.append(s)
        continue
    symbols.add("_" + name.group(1))
if bad:
    sys.stderr.write("declarations of another shape:\n" + "\n".join(bad[:20]) + "\n")
    sys.exit(1)
with open(out_path, "w", encoding="utf-8") as out:
    for symbol in sorted(symbols, key=lambda s: s.encode()):
        out.write(symbol + "\n")
'

# Splits the declared symbols of one architecture by install_names.json and
# writes, sorted, the declared ones it maps to libSystem and, separately, the
# libSystem ones no declaration names; refuses a declared symbol it does not
# map.
select_py='
import json, sys
names_path, arch, declared_path, out_path, extra_path, install_name = sys.argv[1:7]
mapping = json.load(open(names_path, encoding="utf-8"))["symbols"][arch]
declared = [line.rstrip("\n") for line in open(declared_path, encoding="utf-8") if line.strip()]
unmapped = [s for s in declared if s not in mapping]
if unmapped:
    sys.stderr.write("declared but not in install_names.json for %s: %s\n" % (arch, " ".join(unmapped[:40])))
    sys.exit(1)
declared_set = set(declared)
mapped = [s for s, lib in mapping.items() if lib == install_name]
chosen = sorted((s for s in mapped if s in declared_set), key=lambda s: s.encode())
undeclared = sorted((s for s in mapped if s not in declared_set), key=lambda s: s.encode())
with open(out_path, "w", encoding="utf-8") as out:
    for s in chosen:
        out.write(s + "\n")
with open(extra_path, "w", encoding="utf-8") as out:
    for s in undeclared:
        out.write(s + "\n")
'

# The library entry of libSystem: compatibility and current versions.
versions_py='
import json, sys
entry = json.load(open(sys.argv[1], encoding="utf-8"))["libraries"][sys.argv[2]]
print(entry["current_version"], entry["compatibility_version"])
'
read -r current_version compatibility_version < <(python3 -I -c "$versions_py" \
    "$work/stxlib/$api/install_names.json" "$install_name") \
    || fail "install_names.json has no entry for $install_name; nothing written"

for arch in "${archs[@]}"; do
    step "deriving the libSystem symbols for $arch"
    "$seed_root/bin/clang++" -E -P -x objective-c++ -std=c++20 -fblocks "--target=${clang_target[$arch]}" \
        "-resource-dir=$seed_root/llvm/lib/clang/23" -nostdinc++ -nostdlibinc \
        -isystem "$work/stxlib/$api/include" "$work/all.cpp" > "$work/$arch.i" \
        || fail "the seed cannot preprocess the headers for $arch; nothing written"
    python3 -I -c "$extract_py" "$work/$arch.i" "$work/$arch.declared" \
        || fail "the headers hold a declaration this script cannot read for $arch; nothing written"
    python3 -I -c "$select_py" "$work/stxlib/$api/install_names.json" "$arch" "$work/$arch.declared" \
        "$work/$arch.libsystem" "$work/$arch.recorded" "$install_name" \
        || fail "the headers and install_names.json disagree for $arch; nothing written"
    { cat "$work/$arch.libsystem" "$work/$arch.recorded"; printf '%s\n' "${runtime_symbols[@]}"; } \
        | LC_ALL=C sort -u > "$work/$arch.symbols"
    printf '   %s declared, %s of them libSystem'\''s; %s recorded runtime symbols: %s\n' \
        "$(grep -c '' "$work/$arch.declared")" "$(grep -c '' "$work/$arch.libsystem")" \
        "$(grep -c '' "$work/$arch.recorded")" "$(tr '\n' ' ' < "$work/$arch.recorded")"
    printf '   %s symbols exported\n' "$(grep -c '' "$work/$arch.symbols")"

    {
        printf -- '--- !tapi-tbd\n'
        printf '# MIR.Boot seed: libSystem for %s, written by mir/boot/seed/libsystem.sh; regenerate, do not edit.\n' "${tapi_target[$arch]}"
        printf '# STXlib %s. Symbols: the extern declarations of %s/include/ preprocessed for %s\n' \
            "$full_commit" "$api" "${clang_target[$arch]}"
        printf '# that install_names.json maps to %s; the libSystem symbols it records that no declaration names;\n' "$install_name"
        printf '# and the runtime symbols the compiler and linker reference (libsystem.sh).\n'
        sed 's/^/# /' "$work/input-digests"
        printf 'tbd-version:     4\n'
        printf 'targets:         [ %s ]\n' "${tapi_target[$arch]}"
        printf "install-name:    '%s'\n" "$install_name"
        printf 'current-version: %s\n' "$current_version"
        printf 'compatibility-version: %s\n' "$compatibility_version"
        printf 'exports:\n'
        printf '  - targets:         [ %s ]\n' "${tapi_target[$arch]}"
        printf '    symbols:         [ '
        awk 'NR > 1 { printf ",\n                       " } { printf "'\''%s'\''", $0 } END { printf " ]\n" }' "$work/$arch.symbols"
        printf '...\n'
    } > "$work/$arch.tbd"
done

# ---------------------------------------------------------------------------
# Install: <seed>/macos/ replaced as a whole.

step "installing $seed_root/macos/"
root_was_writable=no
[ ! -w "$seed_root" ] || root_was_writable=yes
chmod u+w -- "$seed_root" || fail "cannot make $seed_root writable; nothing written"
for old in "$seed_root/.macos.new" "$seed_root/macos.old"; do
    if [ -e "$old" ]; then
        chmod -R u+w -- "$old"
        rm -rf -- "$old"
    fi
done
mkdir -p -- "$seed_root/.macos.new/x86_64" "$seed_root/.macos.new/arm64"
for arch in "${archs[@]}"; do
    install -m 0644 -- "$work/$arch.tbd" "$seed_root/.macos.new/$arch/libSystem.tbd"
    printf '   %s macos/%s/libSystem.tbd\n' "$(sha256sum < "$work/$arch.tbd" | cut -c 1-64)" "$arch"
done
if [ -e "$seed_root/macos" ]; then
    chmod -R u+w -- "$seed_root/macos"
    mv -- "$seed_root/macos" "$seed_root/macos.old"
fi
mv -- "$seed_root/.macos.new" "$seed_root/macos"
rm -rf -- "$seed_root/macos.old"
chmod -R a-w -- "$seed_root/macos"
if [ "$root_was_writable" = no ]; then
    chmod a-w -- "$seed_root"
fi
step "written; seed.lock is stale until lock.sh runs (runtimes.sh runs it)"
