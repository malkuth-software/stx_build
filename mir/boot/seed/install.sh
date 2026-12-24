#!/usr/bin/env bash
# MIR.Boot seed: install the pinned seed into the yard (mir/boot/SEED.md).
#
# Run by the integrator on the build host as the yard's user, never as root:
#   bash mir/boot/seed/install.sh [--replace] [--seed DIR] [--tapeout DIR]
#
# Copies (never links) the owner's Clang 23.1.7 cut gf2, its two runtime trees
# and its two sysroots from the read-only tapeout into the seed directory,
# copies into lib/ every host object the compiler loads (glibc's loader, C
# library and mathematics library, the C++ library and the unwinder), builds
# the static launchers of bin/ from wrapper.cpp with the seed itself, writes
# seed.lock with lock.sh, and makes the whole seed read-only. Reads the
# tapeout only. On failure the seed directory is left incomplete: it holds
# install.record and no seed.lock, and the next run replaces it.
#
# The seed then runs on any x86-64 Linux kernel: no program of it loads
# anything from the host.
set -euo pipefail
shopt -s inherit_errexit
umask 022

seed_root=/home/fable/mir/seed
tapeout=/home/fable/tapeout
replace=no
here=$(cd "$(dirname "$0")" && pwd -P)

# The host objects the compiler loads, copied into lib/ under their sonames.
# The loader, the C library and the mathematics library come from one glibc
# package and must stay one version; the loader is the one in lib/.
lib_sonames=(ld-linux-x86-64.so.2 libc.so.6 libgcc_s.so.1 libm.so.6 libstdc++.so.6)
glibc_sonames=(ld-linux-x86-64.so.2 libc.so.6 libm.so.6)
loader=ld-linux-x86-64.so.2
# The wrapped programs; each runs under its own name, which selects the driver
# mode of clang and clang++, the flavour of lld and the personality of the
# multi-call utilities.
wrapped=(clang clang++ clang-scan-deps ld.lld ld64.lld lld-link llvm-ar llvm-dlltool llvm-nm
    llvm-objcopy llvm-objdump llvm-ranlib llvm-readelf llvm-symbolizer)
# The driver run by the loader sees the loader as its executable, so it takes
# lib/ for its install directory: from there its default resource directory
# is lib/../lib/clang/23 and its linkers lib/ld.lld, lib/ld64.lld and
# lib/lld-link. These links put the real resource directory and the
# launchers there, for commands that do not name -resource-dir and --ld-path
# themselves; the lock's words name both.
lib_links=(clang ../llvm/lib/clang ld.lld ../bin/ld.lld ld64.lld ../bin/ld64.lld lld-link ../bin/lld-link)

fail() { printf 'install.sh: %s\n' "$*" >&2; exit 1; }
step() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case $1 in
        --replace) replace=yes; shift ;;
        --seed) [ $# -ge 2 ] || fail "--seed needs a directory"; seed_root=$2; shift 2 ;;
        --tapeout) [ $# -ge 2 ] || fail "--tapeout needs a directory"; tapeout=$2; shift 2 ;;
        *) fail "unknown argument: $1" ;;
    esac
done

case $seed_root in /?*) ;; *) fail "the seed directory must be absolute: $seed_root" ;; esac
case $seed_root in */) fail "the seed directory must not end in /: $seed_root" ;; esac
[ "$(id -u)" -ne 0 ] || fail "run as the yard's user, not as root"
[ "$seed_root" != "$HOME" ] || fail "the seed directory cannot be the home directory"

src_llvm=$tapeout/llvm/llvm-23.1.7-gf2-linux-x64-gnu
src_rt_x64=$tapeout/runtimes/linux-x64
src_rt_arm64=$tapeout/runtimes/linux-arm64
src_sys_x64=$tapeout/sysroots/linux-x64
src_sys_arm64=$tapeout/sysroots/linux-arm64
# Pairs of source tree and destination below the seed directory.
copies=(
    "$src_llvm" llvm
    "$src_rt_x64" runtimes/linux-x64
    "$src_rt_arm64" runtimes/linux-arm64
    "$src_sys_x64" sysroots/linux-x64
    "$src_sys_arm64" sysroots/linux-arm64
)

for tool in cmp cp diff dpkg dpkg-query find grep ldd readlink realpath sha256sum sort; do
    command -v "$tool" > /dev/null || fail "missing host tool: $tool"
done
[ -f "$here/lock.sh" ] || fail "lock.sh is not beside install.sh"
[ -f "$here/wrapper.cpp" ] || fail "wrapper.cpp is not beside install.sh"

# ---------------------------------------------------------------------------
# Validate every source before anything is changed.

# A symbolic link may stay only if its target is relative and, applied
# lexically from the link's own directory, never rises above the tree's root.
# $1: the link's path relative to the root; $2: its target.
link_is_inside() {
    local rel=$1 target=$2 dir="" depth=0 part
    local -a parts
    case $target in /*) return 1 ;; esac
    case $rel in */*) dir=${rel%/*} ;; esac
    IFS=/ read -r -a parts <<< "$dir/$target"
    for part in "${parts[@]}"; do
        case $part in
            ''|.) ;;
            ..) depth=$((depth - 1)); [ "$depth" -ge 0 ] || return 1 ;;
            *) depth=$((depth + 1)) ;;
        esac
    done
    return 0
}

# Names and link targets become single-space-separated lock records, so they
# may hold no white space, control character or backslash.
check_tree() {
    local root=$1 bad rel target
    [ -d "$root" ] || fail "missing source tree: $root"
    bad=$(find "$root" ! -type f ! -type l ! -type d -print -quit)
    [ -z "$bad" ] || fail "special file in the source: $bad"
    bad=$(find "$root" -printf '%P\0' | LC_ALL=C grep -z -m 1 '[[:space:][:cntrl:]\]' | tr '\0' '\n' | cat -v) || true
    [ -z "$bad" ] || fail "unrecordable name in $root: $bad"
    bad=$(find "$root" -type l -printf '%l\0' | LC_ALL=C grep -z -m 1 '[[:space:][:cntrl:]\]' | tr '\0' '\n' | cat -v) || true
    [ -z "$bad" ] || fail "unrecordable link target in $root: $bad"
    while IFS=$'\t' read -r rel target; do
        link_is_inside "$rel" "$target" || fail "link points outside its tree: $root/$rel -> $target"
    done < <(find "$root" -type l -printf '%P\t%l\n')
}

step "validating the sources under $tapeout"
for ((i = 0; i < ${#copies[@]}; i += 2)); do
    check_tree "${copies[i]}"
done
[ -f "$src_llvm/toolchain.json" ] || fail "missing $src_llvm/toolchain.json"
for name in "${wrapped[@]}"; do
    [ -e "$src_llvm/bin/$name" ] || fail "the compiler has no bin/$name"
done

# Resolve the host objects the unwrapped compiler loads, by the loader itself.
# ldd prints "name => path (address)", "path (address)" for the loader and
# the vDSO, or "name => not found".
declare -A host_path
step "resolving the host objects bin/clang-23 loads"
while read -r name arrow path rest; do
    if [ "$arrow" = "=>" ] && [ "$path" = "not" ]; then
        fail "bin/clang-23 does not start on this host: $name not found"
    fi
    if [ "$arrow" = "=>" ]; then
        host_path[$name]=$path
    else
        case $name in
            /*) host_path[${name##*/}]=$name ;;
        esac
    fi
done < <(env -i PATH=/usr/bin:/bin ldd "$src_llvm/bin/clang-23")
for name in "${!host_path[@]}"; do
    case " ${lib_sonames[*]} " in
        *" $name "*) ;;
        *) case ${host_path[$name]} in
               "$src_llvm"/*) ;;
               *) fail "bin/clang-23 loads $name from ${host_path[$name]}, which is not in the seed's lib list" ;;
           esac ;;
    esac
done

# The Debian package owning a file, found by an exact path match. With merged
# /usr the database may record the file under either spelling.
owning_package() {
    local file=$1 candidate line owners=""
    for candidate in "$file" "/usr$file" "${file#/usr}"; do
        while IFS= read -r line; do
            case $line in diversion\ *) continue ;; esac
            if [ "${line#*: }" = "$candidate" ]; then
                owners=${line%%: *}
            fi
        done < <(dpkg -S "$candidate" 2> /dev/null || true)
        [ -z "$owners" ] || break
    done
    [ -n "$owners" ] || fail "no installed package owns $file"
    case $owners in *,*) fail "several packages claim $file: $owners" ;; esac
    printf '%s\n' "$owners"
}

declare -A host_real host_package host_version
for soname in "${lib_sonames[@]}"; do
    [ -n "${host_path[$soname]:-}" ] || fail "bin/clang-23 does not load $soname; the seed's lib list is wrong"
    host_real[$soname]=$(realpath -e -- "${host_path[$soname]}")
    host_package[$soname]=$(owning_package "${host_real[$soname]}")
    host_version[$soname]=$(dpkg-query -W -f='${Version}' "${host_package[$soname]}")
    [ -n "${host_version[$soname]}" ] || fail "no version for ${host_package[$soname]}"
    printf '   %s -> %s (%s %s)\n' "$soname" "${host_real[$soname]}" "${host_package[$soname]}" "${host_version[$soname]}"
done
for soname in "${glibc_sonames[@]}"; do
    [ "${host_package[$soname]} ${host_version[$soname]}" = "${host_package[$loader]} ${host_version[$loader]}" ] \
        || fail "$soname comes from ${host_package[$soname]} ${host_version[$soname]}, the loader from ${host_package[$loader]} ${host_version[$loader]}"
done

# ---------------------------------------------------------------------------
# Clear the old seed. Only a directory this script made is removed.

if [ -e "$seed_root" ]; then
    if [ -e "$seed_root/seed.lock" ]; then
        [ "$replace" = yes ] || fail "$seed_root already holds a lock; give --replace to install again"
    elif [ ! -e "$seed_root/install.record" ] && [ -n "$(find "$seed_root" -mindepth 1 -maxdepth 1 -print -quit)" ]; then
        fail "$seed_root exists and was not made by install.sh; remove it by hand"
    fi
    step "removing the earlier seed at $seed_root"
    chmod -R u+w -- "$seed_root"
    rm -rf -- "$seed_root"
fi

# ---------------------------------------------------------------------------
# Copy.

mkdir -p -- "$seed_root"
# install.record marks the directory as this script's from the first moment;
# lock.sh takes the date and the hostlib records from it.
printf 'date %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "$seed_root/install.record"

for ((i = 0; i < ${#copies[@]}; i += 2)); do
    src=${copies[i]}
    dst=$seed_root/${copies[i + 1]}
    step "copying $src to $dst"
    mkdir -p -- "$dst"
    cp -a -- "$src/." "$dst/"
    diff -r --no-dereference -q -- "$src" "$dst" > /dev/null || fail "the copy of $src differs from its source"
    # The lexical check above was made on the source; this one resolves every
    # link physically where it now lives.
    root_real=$(realpath -e -- "$dst")
    while IFS= read -r -d '' link; do
        resolved=$(realpath -m -- "$link")
        case $resolved in
            "$root_real"|"$root_real"/*) ;;
            *) fail "link resolves outside its tree: $link -> $resolved" ;;
        esac
    done < <(find "$dst" -type l -print0)
done

# The AArch64 sysroot's libc.so linker script and every dynamically linked
# AArch64 program name the loader /lib/ld-linux-aarch64.so.1, which Ubuntu's
# usr-merged system provides as a link the sysroot's packaging left out. Add
# it inside the copy, relative, so that the lock records it like every link.
a64_lib=$seed_root/sysroots/linux-arm64/usr/lib
if [ ! -e "$a64_lib/ld-linux-aarch64.so.1" ]; then
    [ -f "$a64_lib/aarch64-linux-gnu/ld-linux-aarch64.so.1" ] \
        || fail "the AArch64 sysroot holds no aarch64-linux-gnu/ld-linux-aarch64.so.1"
    step "adding the usr-merge link usr/lib/ld-linux-aarch64.so.1 to the AArch64 sysroot"
    ln -s aarch64-linux-gnu/ld-linux-aarch64.so.1 "$a64_lib/ld-linux-aarch64.so.1"
fi

step "copying the host objects the compiler loads into lib/"
mkdir -p -- "$seed_root/lib"
for soname in "${lib_sonames[@]}"; do
    cp -- "${host_real[$soname]}" "$seed_root/lib/$soname"
    cmp -s -- "${host_real[$soname]}" "$seed_root/lib/$soname" || fail "the copy of ${host_real[$soname]} differs"
    printf 'hostlib %s %s %s\n' "$soname" "${host_package[$soname]}" "${host_version[$soname]}" >> "$seed_root/install.record"
done
for ((i = 0; i < ${#lib_links[@]}; i += 2)); do
    ln -s -- "${lib_links[i + 1]}" "$seed_root/lib/${lib_links[i]}"
done

# Runs a program of llvm/bin through the seed's own loader and objects, under
# the name of its launcher, in an empty environment but PATH. $1: the name.
seed_run() {
    local name=$1
    shift
    env -i PATH=/usr/bin:/bin "$seed_root/lib/$loader" --library-path "$seed_root/lib" \
        --argv0 "$seed_root/bin/$name" "$seed_root/llvm/bin/$name" "$@"
}

# ---------------------------------------------------------------------------
# The launchers: static programs built from wrapper.cpp by the seed itself,
# from a copy in an empty directory so that no path of this checkout is
# embedded. The driver is not asked to link, because a link through it would
# need the launchers being built; ld.lld links them directly.

step "building the static launchers in bin/"
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT
cp -- "$here/wrapper.cpp" "$build/wrapper.cpp"
mkdir -p -- "$seed_root/bin"
launcher_words=(--target=x86_64-unknown-linux-gnu "-resource-dir=$seed_root/llvm/lib/clang/23"
    -std=c++20 -O2 -ffreestanding -nostdinc -nostdinc++ -fno-exceptions -fno-rtti -fno-stack-protector
    -fno-pic -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -Wdate-time -Werror=date-time)
for name in "${wrapped[@]}"; do
    (cd -- "$build" && seed_run clang++ "${launcher_words[@]}" "-DMIR_WRAPPED=\"$name\"" \
        -c wrapper.cpp -o "$name.o") || fail "compiling the launcher $name"
    (cd -- "$build" && seed_run ld.lld -static --build-id=none -z noexecstack -o "$seed_root/bin/$name" "$name.o") \
        || fail "linking the launcher $name"
    chmod 0755 -- "$seed_root/bin/$name"
done

# ---------------------------------------------------------------------------
# Check the installed seed before locking it.

step "checking the launchers are static"
for name in "${wrapped[@]}"; do
    "$seed_root/bin/llvm-readelf" -l -d "$seed_root/bin/$name" > "$build/$name.elf" \
        || fail "bin/$name cannot be read"
    if grep -q -E 'INTERP|NEEDED' "$build/$name.elf"; then
        fail "bin/$name is not a static program"
    fi
done

step "checking the sonames of lib/"
for soname in "${lib_sonames[@]}"; do
    found=$("$seed_root/bin/llvm-readelf" -d "$seed_root/lib/$soname" | sed -n 's/.*(SONAME).*\[\(.*\)\].*/\1/p')
    [ "$found" = "$soname" ] || fail "lib/$soname carries soname '$found'"
done

# Through the seed's loader every object a wrapped program loads is in the
# seed: lib/, or llvm/lib/ by the run path. The loader lists itself and the
# vDSO without "=>".
step "checking what each wrapped program loads"
for name in "${wrapped[@]}"; do
    real=$(realpath -e -- "$seed_root/llvm/bin/$name")
    while read -r lib arrow path rest; do
        if [ "$arrow" != "=>" ]; then
            case $lib in
                linux-vdso.so.1|*/"$loader") continue ;;
            esac
            path=$lib
        fi
        [ "$path" != "not" ] || fail "$name: $lib not found through the seed's loader"
        # The run path $ORIGIN/../lib is reported unnormalized.
        case $path in /*) path=$(realpath -m -- "$path") ;; esac
        case $path in
            "$seed_root"/llvm/lib/*|"$seed_root"/lib/*) continue ;;
        esac
        fail "$name loads $lib from $path, outside the seed"
    done < <(env -i PATH=/usr/bin:/bin "$seed_root/lib/$loader" --library-path "$seed_root/lib" --list "$real")
done

step "starting each launcher"
for name in "${wrapped[@]}"; do
    # The dlltool personality of llvm-ar has no version option; its loading
    # was checked above.
    [ "$name" != llvm-dlltool ] || continue
    "$seed_root/bin/$name" --version > /dev/null 2>&1 || fail "bin/$name --version failed"
done
version_line=$("$seed_root/bin/clang" --version)
printf '   %s\n' "${version_line%%$'\n'*}"

# ---------------------------------------------------------------------------
# Lock, then make the seed read-only.

step "writing seed.lock"
bash "$here/lock.sh" --seed "$seed_root" > "$seed_root/seed.lock.part"
mv -- "$seed_root/seed.lock.part" "$seed_root/seed.lock"
chmod -R a-w -- "$seed_root"
grep -E '^(name|patchset|glibc-minimum|hostlib|identity) ' "$seed_root/seed.lock"
step "installed; commit $seed_root/seed.lock as mir/boot/seed.lock, then run runtimes.sh"
