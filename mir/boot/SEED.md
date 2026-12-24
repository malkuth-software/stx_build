# The seed

The seed is the compiler from which MIR is reconstructed: the owner's own build of Clang 23.1.7, cut gf2, with its static C++ runtimes for x86-64 and AArch64 Linux and its Ubuntu 24.04 sysroots, copied into the yard and pinned by `mir/boot/seed.lock`. It is a test oracle and the compiler of stage 0 and stage 1; no product path of MIR runs it (plan, section 3, rule 11). Beside it stands the witness, the host's packaged GNU C++ compiler, pinned by `mir/boot/witness.lock`, which later builds a second stage 1. This file is for the integrators of every program; the scripts named here are in `mir/boot/seed/` and run only on the build host, by the MIR.Boot integrator.

## Layout

All paths are under `/home/fable/mir/seed/` on the build host, written by `install.sh` and read-only afterwards (`chmod -R a-w`).

| Path | Content |
|---|---|
| `llvm/` | A copy of `~/tapeout/llvm/llvm-23.1.7-gf2-linux-x64-gnu/`: `bin/` (`clang-23` with `clang`, `clang++` and the other driver names as relative links to it; `lld` with `ld.lld`, `ld64.lld`, `lld-link`; the binary utilities), `lib/libLLVM.so.23.1` and `lib/libclang-cpp.so.23.1` (found by the binaries' run path `$ORIGIN/../lib`), `lib/clang/23/` (the resource directory: builtin headers, and compiler-rt for `x86_64-unknown-linux-gnu` only), `toolchain.json`. |
| `runtimes/linux-x64/`, `runtimes/linux-arm64/` | Copies of `~/tapeout/runtimes/<name>/`: static `lib/libc++.a`, `libc++abi.a`, `libc++experimental.a`, `libunwind.a`, the libc++ headers under `include/`, `runtime-release.json`. |
| `sysroots/linux-x64/`, `sysroots/linux-arm64/` | Copies of `~/tapeout/sysroots/<name>/`: Ubuntu 24.04 package sets with glibc 2.39 and GCC 13's crt objects and `libgcc.a` under `usr/lib/gcc/<triple>/13/`. |
| `hostlib/` | `libstdc++.so.6` and `libgcc_s.so.1`: the real files the compiler loaded from the host at installation, stored under their sonames. |
| `bin/` | The wrappers. |
| `install.record` | The installation's `date` record and one `hostlib` record per object in `hostlib/`, read by `lock.sh`. |
| `seed.lock` | The lock, as committed in `mir/boot/seed.lock`. |

Every symbolic link in a copied tree is relative and resolves inside that tree; `install.sh` refuses any other. glibc's loader and C library are not copied: they must be one version, the platform's, and the lock states instead the minimum glibc the seed's programs need.

## The wrappers

`bin/clang`, `clang++`, `ld.lld`, `llvm-ar`, `llvm-ranlib`, `llvm-objdump`, `llvm-readelf`, `llvm-nm`, `llvm-objcopy`, `llvm-symbolizer` and `llvm-dlltool` are each one `/bin/sh` script of this form:

```sh
#!/bin/sh
LD_LIBRARY_PATH=/home/fable/mir/seed/hostlib exec /usr/bin/env -i PATH=/usr/bin:/bin LD_LIBRARY_PATH=/home/fable/mir/seed/hostlib /home/fable/mir/seed/llvm/bin/clang++ "$@"
```

The tool runs with exactly two environment variables, `PATH=/usr/bin:/bin` and `LD_LIBRARY_PATH` naming `hostlib/`; nothing else of the caller's environment reaches it, so no `CPATH`, `LIBRARY_PATH`, `SOURCE_DATE_EPOCH`, `TMPDIR` or locale changes its output. It is executed under its own name, which selects the driver mode of `clang` and `clang++` and the personality of the multi-call utilities. The driver finds `ld.lld`, `ld64.lld` and `lld-link` in its own directory and passes the same environment to them. `env` itself is started with `hostlib/` on its library path because on a host whose coreutils are the Rust build `env` loads `libgcc_s.so.1`. Call the seed only through `bin/`; a tool under `llvm/bin` run directly loads the host's C++ library. `install.sh` checks that under the wrappers' environment every object a wrapped tool loads is in `llvm/lib/`, in `hostlib/`, or is glibc's (`libc.so.6`, `libm.so.6`, the loader, and glibc's stub libraries), and refuses to install otherwise.

## The scripts

| Script | Run as | Does |
|---|---|---|
| `install.sh [--replace]` | the yard's user | Validates the sources, resolves and copies the host objects, copies the trees, installs the wrappers, checks them, writes `seed.lock` with `lock.sh`, and makes the seed read-only. Refuses if the seed directory holds a lock, unless given `--replace`; replaces an incomplete earlier installation (one with `install.record` and no lock); refuses a directory it did not make. |
| `lock.sh [--records]` | anyone | Prints the lock, or only its `file` and `link` records, to standard output. Prints nothing there on failure. The same seed gives the same lock: the date comes from `install.record`. |
| `verify.sh [--lock FILE]` | anyone | Recomputes the identity from the lock's lines, then every `file` and `link` record from the seed, and exits 1 at the first difference, naming it: a differing record, a path missing from the seed, or a path not in the lock. Use `--lock mir/boot/seed.lock` to check the seed against the repository. |
| `prove.sh` | the yard's user through `sudo` | The proof of self-containment, below. |
| `publish.sh` | the yard's user | Prepared, not run; below. |
| `witness.sh` | the yard's user through `sudo` | Installs the witness and prints `witness.lock`; below. |

Each takes `--seed DIR` (default `/home/fable/mir/seed`); `install.sh` also takes `--tapeout DIR` (default `/home/fable/tapeout`). The tapeout is only read.

## seed.lock

Line-oriented UTF-8 text, one record per line, LF-terminated, words separated by single spaces, no time other than the one `date` record. Records appear in this order:

1. `seed 1`: the format version.
2. `name gf2-clang-23.1.7`.
3. `patchset <hex>`: the toolchain's own patch-set identity, the 64-digit value of `patchset` in `llvm/toolchain.json`.
4. `runtimes <tag> <asset> <sha256>`: from each runtime tree's `runtime-release.json`, its toolchain-cache tag, release asset and the asset's SHA-256; one record per distinct triple, sorted. `lock.sh` takes each value as the one string at a key of that name at any depth of the file and refuses anything but exactly one, naming the candidates.
5. `glibc-minimum <version>`: the highest `GLIBC_` version in the version-needs section of any ELF file under `llvm/bin/`, directly under `llvm/lib/` and under `hostlib/`, read with the seed's `llvm-readelf --version-info`; a needed `GLIBC_ABI_DT_RELR` counts as 2.36. The seed's programs run on an x86-64 Linux host with at least this glibc.
6. `hostlib <soname> <package> <version>`: per object in `hostlib/`, sorted by soname, the Debian package that owned its real file on the host (`dpkg -S`, by exact path, either spelling of merged `/usr`) and that package's version (`dpkg-query -W`) at installation.
7. `date <UTC ISO-8601>`: the moment installation began, `YYYY-MM-DDTHH:MM:SSZ`.
8. The command words, below.
9. `gap <subject> <text>`: what the seed lacks, below.
10. `file <sha256> <size> <path>` per regular file and `symlink <path> <target>` per symbolic link, covering `llvm/`, `runtimes/`, `sysroots/`, `hostlib/` and `bin/`, paths relative to the seed directory, in ascending byte order of path (`LC_ALL=C`). A path or target holds no white space, control character or backslash; the scripts refuse the seed otherwise. Directories, permission bits and times are not recorded.
11. `identity <sha256>`: the SHA-256 of the bytes of every preceding line, each with its LF, with the `date` line removed. It is the seed's identity and the compiler identity in every object key of `seedbuild`; a new installation of the same seed has the same identity.

### The command words

Four kinds of record, each `<kind> <target> <word>...`:

| Record | Holds |
|---|---|
| `compile <target>` | The words of every compile command: target, sysroot, resource directory, and `-Wdate-time -Werror=date-time`, so that a time-dependent macro fails the compile. |
| `link <target>` | The words of every link command: target, sysroot, resource directory, `-fuse-ld=lld`, the compiler runtime and unwinder choice, and the word that removes the build identifier or time stamp. |
| `compile-cxx <target>` | Added to `compile` for a program that uses the C++ library: `-nostdinc++` and `-isystem` for the libc++ headers of the target's runtime tree (its separate `__config_site` directory first, if it has one). |
| `link-cxx <target>` | Added to `link` for such a program: `-nostdlib++`, `-L` for the runtime tree's `lib/`, and `-l:libc++.a -l:libc++abi.a -l:libunwind.a`. |

They are separate because a link option in a `-c` command is an unused argument and `-Werror` turns it into an error. The program is the wrapper `bin/clang` for C or `bin/clang++` for C++; it is not a word of the record. Every path is absolute under `/home/fable/mir/seed`. The words may precede the inputs, since `lld` resolves archive members independently of their position. A C++ link through `bin/clang++` that uses no C++ library adds `-nostdlib++`; `seedbuild` does, since the MIR dialect has no library. Making paths in the output independent of place is `seedbuild`'s: it compiles in a view directory with relative paths and `-ffile-compilation-dir=/mir`.

| Target | `compile` | `link` |
|---|---|---|
| `x86_64-linux` | `--target=x86_64-unknown-linux-gnu --sysroot=<seed>/sysroots/linux-x64 -resource-dir=<seed>/llvm/lib/clang/23 -Wdate-time -Werror=date-time` | the first three, `-fuse-ld=lld --rtlib=compiler-rt --unwindlib=none -Wl,--build-id=none` |
| `aarch64-linux` | the same over `linux-arm64` and `aarch64-unknown-linux-gnu` | the first three, `-fuse-ld=lld --rtlib=libgcc --unwindlib=none -Wl,--build-id=none` |
| `x86_64-macos`, `aarch64-macos` | `--target=<arch>-apple-macos13 -resource-dir=<seed>/llvm/lib/clang/23 -nostdlibinc -Wdate-time -Werror=date-time` | `--target=<arch>-apple-macos13 -resource-dir=… -fuse-ld=lld -nostdlib`, reaching `ld64.lld` |
| `x86_64-windows`, `aarch64-windows` | `--target=<arch>-pc-windows-msvc -resource-dir=… -nostdlibinc -mno-incremental-linker-compatible -Wdate-time -Werror=date-time` | `--target=<arch>-pc-windows-msvc -resource-dir=… -fuse-ld=lld -nostdlib -Wl,/Brepro`, reaching `lld-link` |

The Linux records have `compile-cxx` and `link-cxx` companions over `runtimes/linux-x64` and `runtimes/linux-arm64`; the macOS and Windows records have none, because the seed holds no C++ runtime for them. On AArch64 Linux the compiler runtime is the sysroot's static `libgcc.a`, because the seed has no compiler-rt for that target. macOS and Windows have no SDK: `-nostdlibinc` keeps the host's `/usr/include` out while keeping the resource directory's builtin headers, and `-nostdlib` links only the inputs given, which are MIR.Core's `.tbd` stubs on macOS and, on Windows, import libraries made from MIR.Core's `.def` files with `bin/llvm-dlltool`. `-mno-incremental-linker-compatible` stops the compiler writing the time into COFF objects, which it does by default for the MSVC environment; `/Brepro` is `lld-link`'s option for a time stamp derived from content (`--no-insert-timestamp` belongs to the MinGW driver, which these targets do not use).

### The gaps

`gap aarch64-linux`: no compiler-rt for `aarch64-unknown-linux-gnu`, so links take the sysroot's `libgcc.a` and there is no sanitizer runtime for AArch64. `gap <arch>-macos` and `gap <arch>-windows`: the command words are not yet exercised, and the seed holds no SDK, compiler-rt or C++ runtime for these targets. `gap host`: the seed's own programs run only on x86-64 Linux with at least `glibc-minimum`. `lock.sh` refuses to write the AArch64 and macOS/Windows gaps if the resource directory holds compiler-rt for any target but x86-64 Linux. A gap is recorded, never worked around.

## The proof of self-containment

`prove.sh`, through `sudo`, shows that the seed needs nothing of the host but glibc, `/bin/sh` and `/usr/bin/env`:

1. Outside any namespace the unwrapped `llvm/bin/clang-23` starts, so the host objects it loads are present.
2. In a private mount namespace (`unshare --mount --propagation private`) every host copy of `libstdc++.so.6` and `libgcc_s.so.1` the loader could find (where the unwrapped compiler finds it, every x86-64 entry of the loader cache, the default directories) and the real file behind each is covered by a bind mount of `/dev/null`, and `/usr/lib/llvm-21`, `/usr/lib/gcc`, `/usr/lib/gcc-cross`, `/usr/libexec/gcc`, `/usr/libexec/gcc-cross` and `/usr/aarch64-linux-gnu` by an empty directory, where they exist.
3. There the unwrapped `clang-23` must fail to start with a message naming a hidden object.
4. There `bin/clang++` compiles, with the lock's `compile` words, `-Werror -O2 -c`, and links, with its `link` words, `-Werror -nostdlib++`, for `x86_64-linux` and `aarch64-linux`, the program `int main(int argc, char **) { return 40 + 3 * argc; }`. Each result must have the right machine and need no C++ library or unwinder.
5. The x86-64 program runs natively and the AArch64 program under `qemu-aarch64` (the static build if installed) with `QEMU_LD_PREFIX=<seed>/sysroots/linux-arm64`; each must return 49 for two arguments. A dynamic `qemu-aarch64` that itself loads a hidden object runs the AArch64 program after the namespace, and the script says so.

Every step is printed; the first failure ends the run with status 1. The compile and run steps run as the invoking user. Inside the namespace only bash, util-linux, `grep`, `sed`, `qemu` and the seed run, never coreutils, which may themselves load `libgcc_s.so.1`.

## Publication

The seed exists only on the build host and is published nowhere. `publish.sh` prepares its publication and performs none: it verifies the seed, packs `bin`, `hostlib`, `install.record`, `llvm`, `runtimes`, `seed.lock` and `sysroots` into `mir-seed-<first 16 hex of identity>.tar.zst` under `/home/fable/mir/publish/<tag>/` with `tar --format=posix --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --pax-option=exthdr.name=%d/PaxHeaders/%f,delete=atime,delete=ctime` and `zstd -19 -T1`, writes each archive's SHA-256 beside it, and prints the `gh release create mir-seed-<16 hex> --repo malkuth-software/stx_build` command with the archives, their hash files and the lock attached. If the archive reaches 2 GiB it is replaced by one archive per top-level folder and one for the two root files. Unpacked into `/home/fable/mir/seed`, the archive passes `verify.sh`. Publication is the owner's decision, brought by the Coordinator; the command is run only on that ruling.

## The witness

`witness.sh`, through `sudo`, installs `g++-15` at the pinned version (15.2.0-16ubuntu1 by default, `--version` to change it) with `apt-get install --no-install-recommends g++-15=<version>`, after a simulation that refuses the unversioned `gcc`, `g++`, `cpp` and `c++` packages, and requires that `/usr/bin/cc`, `c++`, `gcc`, `g++` and `cpp` are unchanged afterwards. It runs no `apt-get update`; a version missing from the package lists is a refusal naming the versions present. It then prints `witness.lock`: `witness 1`; `package <name> <version>` for `g++-15`, `gcc-15`, `cpp-15`, `libstdc++-15-dev`, `libgcc-15-dev`, `binutils` and the closure of their `Depends` and `Pre-Depends` over installed packages, names as `dpkg-query` spells them (`${binary:Package}`, with the architecture for multi-arch packages), sorted; `file <sha256> <size> <path>` for every regular file those packages own that exists (`dpkg -L`, symbolic links and absent files omitted), sorted by path, the path being the rest of the line; `identity <sha256>` over the preceding lines. Nothing else is done with the witness until the `witness` module of the plan begins.
