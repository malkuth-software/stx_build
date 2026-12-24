#!/usr/bin/env bash
# MIR.Boot seed: print seed.lock for the installed seed (mir/boot/SEED.md).
#
# Run on the build host after install.sh:
#   bash mir/boot/seed/lock.sh [--seed DIR]            the whole lock
#   bash mir/boot/seed/lock.sh [--seed DIR] --records  only its file and symlink records
#
# Writes to standard output only, and only once the whole lock is computed;
# a failure prints nothing there and names its cause on standard error.
# Reads the seed; changes nothing but asks the seed's driver which builtins
# archive it takes for each macOS and Windows target. The date and the hostlib
# records come from install.record, written by install.sh, so that repeated
# runs print the same lock until the seed is installed again.
set -euo pipefail
shopt -s inherit_errexit

seed_root=/home/fable/mir/seed
mode=lock
tab=$'\t'
tops=(llvm runtimes sysroots lib bin)

fail() { printf 'lock.sh: %s\n' "$*" >&2; exit 1; }

while [ $# -gt 0 ]; do
    case $1 in
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        --records) mode=records; shift ;;
        *) fail "unknown argument: $1" ;;
    esac
done
case $seed_root in /?*) ;; *) fail "the seed directory must be absolute: $seed_root" ;; esac
cd -- "$seed_root" || fail "no seed at $seed_root"

# src/ holds the source the seed's own additions are built from
# (runtimes.sh); it is recorded like every other tree once it exists.
source_name=llvm-runtimes-23.1.7
if [ -d src ]; then
    tops+=(src)
    other_src=$(find src -mindepth 1 -maxdepth 1 ! -name "$source_name" -printf '%f ')
    [ -z "$other_src" ] || fail "src/ holds more than $source_name ($other_src); revise the source records"
    [ -d "src/$source_name" ] || fail "src/ exists without src/$source_name"
fi

# macos/ and windows/ hold the link inputs libsystem.sh and implibs.sh write
# from STXlib; each is recorded like every other tree once it exists.
for top in macos windows; do
    if [ -d "$top" ]; then
        tops+=("$top")
    fi
done

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

# ---------------------------------------------------------------------------
# The file and symlink records, in ascending byte order of path.

emit_records() {
    local top bad
    for top in "${tops[@]}"; do
        [ -d "$top" ] || fail "missing $seed_root/$top"
    done
    bad=$(find "${tops[@]}" ! -type f ! -type l ! -type d -print -quit)
    [ -z "$bad" ] || fail "special file in the seed: $bad"
    # A path or link target is one word of a record.
    bad=$( { find "${tops[@]}" -printf '%p\0'; find "${tops[@]}" -type l -printf '%l\0'; } \
        | LC_ALL=C grep -z -m 1 '[[:space:][:cntrl:]\]' | tr '\0' '\n' | cat -v ) || true
    [ -z "$bad" ] || fail "unrecordable name or link target in the seed: $bad"

    find "${tops[@]}" -type f -printf '%p\t%s\n' | LC_ALL=C sort -t "$tab" -k1,1 > "$work/sizes"
    find "${tops[@]}" -type f -print0 | xargs -0 -r sha256sum -- \
        | awk '{ print $2 "\t" $1 }' | LC_ALL=C sort -t "$tab" -k1,1 > "$work/hashes"
    # Both listings hold the same paths in the same order; pair them line by line.
    paste "$work/sizes" "$work/hashes" \
        | awk -F '\t' '$1 != $3 { exit 1 } { print $1 "\tfile " $4 " " $2 " " $1 }' > "$work/files" \
        || fail "the size and hash listings of the seed disagree"
    find "${tops[@]}" -type l -printf '%p\tsymlink %p %l\n' > "$work/links"
    LC_ALL=C sort -t "$tab" -k1,1 "$work/files" "$work/links" | cut -f 2-
}

if [ "$mode" = records ]; then
    emit_records > "$work/records"
    cat "$work/records"
    exit 0
fi

# ---------------------------------------------------------------------------
# Values read from the seed's own JSON descriptions.

# Prints the one string value at a key named KEY, at any depth, that has the
# shape KIND (hex64: 64 lowercase hex digits; archive: a .tar.* file name;
# word: no white space). A key equal to KEY wins over keys containing it.
# Anything but exactly one distinct value is a failure naming the candidates,
# because the files' schema is not ours and must not be guessed silently.
json_py='
import json, re, sys
path, want, kind = sys.argv[1], sys.argv[2], sys.argv[3]
shapes = {"hex64": r"[0-9a-f]{64}", "archive": r"\S+\.tar\.(xz|zst|gz)", "word": r"\S+"}
with open(path, "rb") as f:
    doc = json.load(f)
exact, partial = [], []
stack = [("", doc)]
while stack:
    key, node = stack.pop()
    if isinstance(node, dict):
        for k in node:
            stack.append((k, node[k]))
    elif isinstance(node, list):
        for v in node:
            stack.append((key, v))
    elif isinstance(node, str) and re.fullmatch(shapes[kind], node):
        if key.lower() == want:
            exact.append(node)
        elif want in key.lower():
            partial.append(node)
found = sorted(set(exact if exact else partial))
if len(found) != 1:
    sys.stderr.write("%s: %d values for %s (%s): %s\n" % (path, len(found), want, kind, " ".join(found)))
    sys.exit(1)
print(found[0])
'
json_value() {
    python3 -I -c "$json_py" "$1" "$2" "$3" || fail "cannot read $2 from $seed_root/$1"
}

patchset=$(json_value llvm/toolchain.json patchset hex64)

# One record per distinct release; both runtime trees may name the same one.
runtimes_records() {
    local rt tag asset sha
    : > "$work/runtimes.unsorted"
    for rt in runtimes/linux-x64 runtimes/linux-arm64; do
        [ -f "$rt/runtime-release.json" ] || fail "missing $seed_root/$rt/runtime-release.json"
        tag=$(json_value "$rt/runtime-release.json" tag word)
        asset=$(json_value "$rt/runtime-release.json" asset archive)
        sha=$(json_value "$rt/runtime-release.json" sha256 hex64)
        printf 'runtimes %s %s %s\n' "$tag" "$asset" "$sha" >> "$work/runtimes.unsorted"
    done
    LC_ALL=C sort -u "$work/runtimes.unsorted"
}

# ---------------------------------------------------------------------------
# The minimum glibc: the highest GLIBC_ version any of the seed's own programs
# or the shared objects they load requires, read from each ELF file's
# version-needs section with the seed's llvm-readelf. The platform's glibc
# must be at least this version: the seed carries none.

glibc_minimum() {
    local f magic
    : > "$work/glibc"
    while IFS= read -r -d '' f; do
        magic=$(head -c 4 -- "$f" | od -An -tx1 | tr -d ' \n')
        [ "$magic" = 7f454c46 ] || continue
        "$seed_root/bin/llvm-readelf" --version-info "$f" > "$work/version-info" \
            || fail "llvm-readelf cannot read $f"
        # GLIBC_ABI_DT_RELR is required by objects with packed relative
        # relocations and exists from glibc 2.36.
        awk '
            /^Version needs section/ { inside = 1; next }
            inside && (/^[^ \t]/ || /^[ \t]*$/) { inside = 0 }
            inside {
                line = $0
                if (line ~ /GLIBC_ABI_DT_RELR/) print "2.36"
                while (match(line, /GLIBC_[0-9]+(\.[0-9]+)*/)) {
                    print substr(line, RSTART + 6, RLENGTH - 6)
                    line = substr(line, RSTART + RLENGTH)
                }
            }
        ' "$work/version-info" >> "$work/glibc"
    done < <(find llvm/bin lib -type f -print0; find llvm/lib -maxdepth 1 -type f -print0)
    [ -s "$work/glibc" ] || fail "no GLIBC_ version found in any ELF file of the seed"
    LC_ALL=C sort -t . -k1,1n -k2,2n -k3,3n -u "$work/glibc" | tail -n 1
}

# ---------------------------------------------------------------------------
# The command words. The program is the launcher bin/clang (C) or bin/clang++
# (C++), named by the compiler and compiler-c records. Each target has compile
# words and link words, because a link option in a compile command is an
# unused argument and -Werror makes it an error; the C++ library's words are
# separate again, for programs that use it. Every record names the resource
# directory, and every link record the linker by --ld-path to its launcher,
# so that nothing depends on where the driver finds itself. Nothing is taken
# from the environment.

S=$seed_root
resource=$S/llvm/lib/clang/23
[ -d llvm/lib/clang/23/include ] || fail "missing the resource directory llvm/lib/clang/23"
[ -f llvm/lib/clang/23/lib/x86_64-unknown-linux-gnu/libclang_rt.builtins.a ] \
    || fail "missing compiler-rt builtins for x86_64-unknown-linux-gnu"
[ -f sysroots/linux-arm64/usr/lib/gcc/aarch64-linux-gnu/13/libgcc.a ] \
    || fail "missing the AArch64 sysroot's libgcc.a"
# The builtins archive the driver takes for each macOS and Windows target, as
# it names it itself (runtimes.sh installs them there), and whether it is
# present. Both macOS targets may name one universal archive.
declare -A builtins_of builtins_present
other_targets=(x86_64-apple-macos13 aarch64-apple-macos13 x86_64-pc-windows-msvc aarch64-pc-windows-msvc)
known_rt=" x86_64-unknown-linux-gnu aarch64-unknown-linux-gnu "
for triple in "${other_targets[@]}"; do
    archive=$("$S/bin/clang" "--target=$triple" "-resource-dir=$resource" --rtlib=compiler-rt -print-libgcc-file-name) \
        || fail "the driver names no builtins archive for $triple"
    case $archive in
        "$resource"/lib/?*/?*) ;;
        *) fail "the driver names $archive for $triple, outside $resource/lib" ;;
    esac
    # One archive per macOS architecture (runtimes.sh: the seed has no
    # llvm-lipo to make the universal archive the driver names).
    case $triple in
        x86_64-apple-macos13) archive=${archive%/*}/libclang_rt.osx.x86_64.a ;;
        aarch64-apple-macos13) archive=${archive%/*}/libclang_rt.osx.arm64.a ;;
    esac
    builtins_of[$triple]=$archive
    builtins_present[$triple]=no
    if [ -f "$archive" ]; then
        builtins_present[$triple]=yes
    fi
    relative=${archive#"$resource"/lib/}
    known_rt="$known_rt${relative%%/*} "
done

# The link and gap records below state which runtimes the seed holds; refuse
# to state them if the seed holds compiler-rt for a target they do not know.
other_rt=""
for entry in llvm/lib/clang/23/lib/*; do
    case $known_rt in
        *" ${entry##*/} "*) ;;
        *) other_rt="$other_rt${entry##*/} " ;;
    esac
done
[ -z "$other_rt" ] || fail "compiler-rt exists for targets the lock does not know ($other_rt); revise the gap records"

# The AArch64 compiler-rt, built into the seed by aarch64-runtime.sh, decides
# by its presence the AArch64 compiler runtime and the AArch64 gap. Each group
# of files is present whole or absent whole.
a64_rt=llvm/lib/clang/23/lib/aarch64-unknown-linux-gnu
a64_builtin_files=(libclang_rt.builtins.a clang_rt.crtbegin.o clang_rt.crtend.o)
a64_sanitizer_files=(libclang_rt.asan.a libclang_rt.asan_cxx.a libclang_rt.asan_static.a
    libclang_rt.ubsan_standalone.a libclang_rt.ubsan_standalone_cxx.a)

# Prints yes when every named file is in $a64_rt, no when none is; fails on a
# part.
a64_group_present() {
    local what=$1 name present=0
    shift
    for name in "$@"; do
        if [ -f "$a64_rt/$name" ]; then
            present=$((present + 1))
        fi
    done
    if [ "$present" -eq "$#" ]; then
        printf 'yes'
    elif [ "$present" -eq 0 ]; then
        printf 'no'
    else
        fail "$a64_rt holds $present of the $# $what files; rerun aarch64-runtime.sh"
    fi
}
a64_builtins=$(a64_group_present builtin "${a64_builtin_files[@]}")
a64_sanitizers=$(a64_group_present sanitizer "${a64_sanitizer_files[@]}")
[ "$a64_sanitizers" = no ] || [ "$a64_builtins" = yes ] \
    || fail "$a64_rt holds the sanitizer runtimes without the builtins; rerun aarch64-runtime.sh"
if [ "$a64_builtins" = yes ]; then
    a64_rtlib=compiler-rt
else
    a64_rtlib=libgcc
fi

# The libc++ include words of one runtime tree: the directory of its
# __config_site first when it is a separate per-target directory, then
# include/c++/v1.
cxx_includes() {
    local rt=$1 site count
    [ -f "$rt/include/c++/v1/__config" ] || fail "missing $seed_root/$rt/include/c++/v1/__config"
    site=$(find "$rt/include" -name __config_site -type f)
    count=$(printf '%s' "$site" | grep -c '^' || true)
    [ "$count" -eq 1 ] || fail "$count __config_site files under $seed_root/$rt/include"
    site=${site%/__config_site}
    if [ "$site" != "$rt/include/c++/v1" ]; then
        printf -- '-isystem %s/%s ' "$S" "$site"
    fi
    printf -- '-isystem %s/%s/include/c++/v1' "$S" "$rt"
}

cxx_links() {
    local rt=$1 a
    for a in libc++.a libc++abi.a libunwind.a; do
        [ -f "$rt/lib/$a" ] || fail "missing $seed_root/$rt/lib/$a"
    done
    printf -- '-nostdlib++ -L%s/%s/lib -l:libc++.a -l:libc++abi.a -l:libunwind.a' "$S" "$rt"
}

stable='-Wdate-time -Werror=date-time'
# Every compile and link record begins with this, so that no configuration
# file beside the driver can change a command.
noconfig=--no-default-config
x64="--target=x86_64-unknown-linux-gnu --sysroot=$S/sysroots/linux-x64 -resource-dir=$resource"
a64="--target=aarch64-unknown-linux-gnu --sysroot=$S/sysroots/linux-arm64 -resource-dir=$resource"

# The archive word of one macOS or Windows link record: the builtins archive
# by absolute path when the seed holds it, else nothing. $1: triple.
builtins_word() {
    if [ "${builtins_present[$1]}" = yes ]; then
        printf ' %s' "${builtins_of[$1]}"
    fi
}

# The libSystem stub of one macOS architecture by absolute path, after the
# builtins archive, when the seed holds it. $1: x86_64 or arm64.
declare -A stub_present
for arch in x86_64 arm64; do
    stub_present[$arch]=no
    if [ -f "macos/$arch/libSystem.tbd" ]; then
        stub_present[$arch]=yes
    fi
done
[ ! -d macos ] || [ "${stub_present[x86_64]} ${stub_present[arm64]}" = "yes yes" ] \
    || fail "macos/ holds the libSystem stub of only one architecture; rerun libsystem.sh"
stub_word() {
    if [ "${stub_present[$1]}" = yes ]; then
        printf ' %s/macos/%s/libSystem.tbd' "$S" "$1"
    fi
}

# The import-library directory of one Windows architecture, when the seed
# holds it: the manifest names the libraries, the link finds them there.
# $1: x86_64 or aarch64.
declare -A implibs_present
for arch in x86_64 aarch64; do
    implibs_present[$arch]=no
    if [ -d "windows/$arch" ]; then
        implibs_present[$arch]=yes
    fi
done
[ ! -d windows ] || [ "${implibs_present[x86_64]} ${implibs_present[aarch64]}" = "yes yes" ] \
    || fail "windows/ holds the import libraries of only one architecture; rerun implibs.sh"
implibs_word() {
    if [ "${implibs_present[$1]}" = yes ]; then
        printf ' -L%s/windows/%s' "$S" "$1"
    fi
}

# The target-free records: the programs, the dialect's warning words, and the
# words that make embedded paths independent of where a build ran.
compiler_records() {
    printf 'compiler %s/bin/clang++\n' "$S"
    printf 'compiler-c %s/bin/clang\n' "$S"
    printf 'warnings -Wall -Wextra -Werror\n'
    printf 'placement -ffile-compilation-dir=/mir\n'
}

prefix_records() {
    local arch x64_inc x64_lib a64_inc a64_lib
    x64_inc=$(cxx_includes runtimes/linux-x64)
    x64_lib=$(cxx_links runtimes/linux-x64)
    a64_inc=$(cxx_includes runtimes/linux-arm64)
    a64_lib=$(cxx_links runtimes/linux-arm64)
    printf 'compile x86_64-linux %s %s %s\n' "$noconfig" "$x64" "$stable"
    printf 'link x86_64-linux %s %s --ld-path=%s/bin/ld.lld --rtlib=compiler-rt --unwindlib=none -Wl,--build-id=none\n' "$noconfig" "$x64" "$S"
    printf 'compile-cxx x86_64-linux -nostdinc++ %s\n' "$x64_inc"
    printf 'link-cxx x86_64-linux %s\n' "$x64_lib"
    printf 'link-sanitize x86_64-linux -fsanitize=address,undefined -fno-sanitize-recover=all -L%s/runtimes/linux-x64/lib -l:libc++abi.a -l:libunwind.a\n' "$S"
    printf 'compile aarch64-linux %s %s %s\n' "$noconfig" "$a64" "$stable"
    printf 'link aarch64-linux %s %s --ld-path=%s/bin/ld.lld --rtlib=%s --unwindlib=none -Wl,--build-id=none\n' "$noconfig" "$a64" "$S" "$a64_rtlib"
    printf 'compile-cxx aarch64-linux -nostdinc++ %s\n' "$a64_inc"
    printf 'link-cxx aarch64-linux %s\n' "$a64_lib"
    if [ "$a64_sanitizers" = yes ]; then
        printf 'link-sanitize aarch64-linux -fsanitize=address,undefined -fno-sanitize-recover=all -L%s/runtimes/linux-arm64/lib -l:libc++abi.a -l:libunwind.a\n' "$S"
    fi
    # On Mach-O and COFF -fuse-ld=lld stays beside --ld-path: it tells the
    # driver that the linker is lld, which changes the arguments it passes.
    # Every Mach-O link writes the ad-hoc signature, which the arm64 loader
    # requires; it then names the builtins archive and the libSystem stub.
    local stub_arch
    for arch in x86_64 aarch64; do
        stub_arch=$arch
        [ "$arch" != aarch64 ] || stub_arch=arm64
        printf 'compile %s-macos %s --target=%s-apple-macos13 -resource-dir=%s %s\n' "$arch" "$noconfig" "$arch" "$resource" "$stable"
        printf 'link %s-macos %s --target=%s-apple-macos13 -resource-dir=%s --ld-path=%s/bin/ld64.lld -fuse-ld=lld -nostdlib -Wl,-adhoc_codesign%s%s\n' \
            "$arch" "$noconfig" "$arch" "$resource" "$S" "$(builtins_word "$arch-apple-macos13")" "$(stub_word "$stub_arch")"
    done
    # lld-link takes /Brepro, not the MinGW driver's --no-insert-timestamp;
    # the compiler stamps COFF objects with the time unless told
    # -mno-incremental-linker-compatible. The clang++ driver leaves
    # -fms-omit-default-lib unused (an error under -Werror; it belongs to the
    # clang-cl driver), so the default-library directives objects may carry
    # are ignored at the link by /nodefaultlib instead.
    for arch in x86_64 aarch64; do
        printf 'compile %s-windows %s --target=%s-pc-windows-msvc -resource-dir=%s -mno-incremental-linker-compatible %s\n' "$arch" "$noconfig" "$arch" "$resource" "$stable"
        printf 'link %s-windows %s --target=%s-pc-windows-msvc -resource-dir=%s --ld-path=%s/bin/lld-link -fuse-ld=lld -nostdlib -Wl,/Brepro -Wl,/nodefaultlib%s%s\n' \
            "$arch" "$noconfig" "$arch" "$resource" "$S" "$(implibs_word "$arch")" "$(builtins_word "$arch-pc-windows-msvc")"
    done
}

gap_records() {
    local arch
    if [ "$a64_builtins" = no ]; then
        printf 'gap aarch64-linux the seed holds no compiler-rt for aarch64-unknown-linux-gnu: links take the sysroot'\''s static libgcc.a (--rtlib=libgcc) and no sanitizer runtime exists for this target\n'
    elif [ "$a64_sanitizers" = no ]; then
        printf 'gap aarch64-linux the seed holds no sanitizer runtime for aarch64-unknown-linux-gnu\n'
    fi
    local held
    for arch in x86_64 aarch64; do
        held="no compiler-rt"
        [ "${builtins_present[$arch-apple-macos13]}" = no ] || held="compiler-rt builtins only"
        printf 'gap %s-macos compile and link words not yet exercised; the seed holds no SDK or C++ runtime and %s for this target; links take the libSystem stub of macos/ through ld64.lld; ___chkstk_darwin is libSystem'\''s, not a builtin\n' "$arch" "$held"
    done
    for arch in x86_64 aarch64; do
        held="no compiler-rt"
        [ "${builtins_present[$arch-pc-windows-msvc]}" = no ] || held="compiler-rt builtins only"
        printf 'gap %s-windows compile and link words not yet exercised; the seed holds no SDK or C++ runtime and %s for this target; links take the import libraries of windows/, made by bin/llvm-dlltool from STXlib'\''s .def files, through lld-link; __chkstk and _fltused are the MSVC runtime'\''s, not builtins, and come from STXlib'\''s own startup (src/hosted/windows_msvc_startup/)\n' "$arch" "$held"
    done
    printf 'gap host the seed'\''s own programs run only on x86-64 Linux with the platform'\''s glibc at or above glibc-minimum\n'
}

# ---------------------------------------------------------------------------
# Assemble the lock.

[ -f install.record ] || fail "no install.record; run install.sh first"
grep '^date ' install.record > "$work/date" || fail "install.record has no date"
[ "$(grep -c '^' "$work/date")" -eq 1 ] || fail "install.record has several dates"
grep '^hostlib ' install.record | LC_ALL=C sort > "$work/hostlib" || fail "install.record has no hostlib records"
[ "$(grep -c '^' "$work/hostlib")" -eq 2 ] || fail "install.record must hold two hostlib records"

runtimes_records > "$work/runtimes"
glibc=$(glibc_minimum)
compiler_records > "$work/compiler"
prefix_records > "$work/prefix"
gap_records > "$work/gap"
emit_records > "$work/records"

# The source record: the SHA-256 of the file and symlink records below
# src/<name>/, in the lock's order, each with its LF.
: > "$work/source"
if [ -d "src/$source_name" ]; then
    awk -v p="src/$source_name/" '
        $1 == "file" && index($4, p) == 1 { print; next }
        $1 == "symlink" && index($2, p) == 1 { print }
    ' "$work/records" > "$work/source-records"
    [ -s "$work/source-records" ] || fail "src/$source_name holds no file"
    printf 'source %s %s\n' "$source_name" "$(sha256sum < "$work/source-records" | cut -c 1-64)" > "$work/source"
fi

{
    printf 'seed 1\n'
    printf 'name gf2-clang-23.1.7\n'
    printf 'patchset %s\n' "$patchset"
    cat "$work/runtimes"
    printf 'glibc-minimum %s\n' "$glibc"
    cat "$work/hostlib"
    cat "$work/source"
    cat "$work/date"
    cat "$work/compiler"
    cat "$work/prefix"
    cat "$work/gap"
    cat "$work/records"
} > "$work/body"

# The identity is the SHA-256 of every line above, each ending in LF, with the
# date line removed.
identity=$(grep -v '^date ' "$work/body" | sha256sum | cut -c 1-64)
cat "$work/body"
printf 'identity %s\n' "$identity"
