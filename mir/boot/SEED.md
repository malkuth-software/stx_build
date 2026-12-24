# The seed

The seed is the compiler from which MIR is reconstructed: the owner's own build of Clang 23.1.7, cut gf2, with its static C++ runtimes for x86-64 and AArch64 Linux and its Ubuntu 24.04 sysroots, copied into the yard, completed with the compiler runtimes the cut lacks, and pinned by `mir/boot/seed.lock`. It runs on any x86-64 Linux kernel: every shared object its programs load, glibc's loader and C library included, is inside it. It is a test oracle and the compiler of stage 0 and stage 1; no product path of MIR runs it (plan, section 3, rule 11). Beside it stands the witness, the host's packaged GNU C++ compiler, pinned by `mir/boot/witness.lock`, which later builds a second stage 1. This file is for the integrators of every program; the scripts named here are in `mir/boot/seed/` and run only on the build host, by the MIR.Boot integrator.

## Layout

All paths are under `/home/fable/mir/seed/` on the build host, written by `install.sh` and `runtimes.sh` and read-only afterwards (`chmod -R a-w`).

| Path | Content |
|---|---|
| `llvm/` | A copy of `~/tapeout/llvm/llvm-23.1.7-gf2-linux-x64-gnu/`: `bin/` (`clang-23` with `clang`, `clang++` and the other driver names as relative links to it; `lld` with `ld.lld`, `ld64.lld`, `lld-link`; the binary utilities; `clang-scan-deps`), `lib/libLLVM.so.23.1` and `lib/libclang-cpp.so.23.1` (found by the binaries' run path `$ORIGIN/../lib`), `lib/clang/23/` (the resource directory: builtin headers; compiler-rt for `x86_64-unknown-linux-gnu` as shipped; compiler-rt for `aarch64-unknown-linux-gnu` and the builtins for macOS and Windows as built by `runtimes.sh`), `toolchain.json`. |
| `runtimes/linux-x64/`, `runtimes/linux-arm64/` | Copies of `~/tapeout/runtimes/<name>/`: static `lib/libc++.a`, `libc++abi.a`, `libc++experimental.a`, `libunwind.a`, the libc++ headers under `include/`, `runtime-release.json`. |
| `sysroots/linux-x64/`, `sysroots/linux-arm64/` | Copies of `~/tapeout/sysroots/<name>/`: Ubuntu 24.04 package sets with glibc 2.39 and GCC 13's crt objects and `libgcc.a` under `usr/lib/gcc/<triple>/13/`. The AArch64 sysroot gains the usr-merge link `usr/lib/ld-linux-aarch64.so.1 -> aarch64-linux-gnu/ld-linux-aarch64.so.1`, which every dynamically linked AArch64 program names through `/lib`. |
| `src/llvm-runtimes-23.1.7/` | The llvm-project 23.1.7 runtimes source from which `runtimes.sh` builds the added runtimes; below. |
| `lib/` | `ld-linux-x86-64.so.2`, `libc.so.6`, `libm.so.6`, `libstdc++.so.6` and `libgcc_s.so.1`: the real files the compiler loaded from the host at installation, stored under their sonames; the loader and the two glibc libraries come from one package version. Beside them the links `clang -> ../llvm/lib/clang`, `ld.lld -> ../bin/ld.lld`, `ld64.lld -> ../bin/ld64.lld`, `lld-link -> ../bin/lld-link`, explained under the launchers. |
| `bin/` | The launchers. |
| `install.record` | The installation's `date` record and one `hostlib` record per object in `lib/`, read by `lock.sh`. |
| `seed.lock` | The lock, as committed in `mir/boot/seed.lock`. |

Every symbolic link of a copied tree is relative and resolves inside that tree; `install.sh` refuses any other.

## The launchers

`bin/clang`, `clang++`, `clang-scan-deps`, `ld.lld`, `ld64.lld`, `lld-link`, `llvm-ar`, `llvm-dlltool`, `llvm-nm`, `llvm-objcopy`, `llvm-objdump`, `llvm-ranlib`, `llvm-readelf` and `llvm-symbolizer` are static x86-64 programs, each built by `install.sh` from `mir/boot/seed/wrapper.cpp` with the seed itself (`-ffreestanding`, no header, its own `_start`, raw system calls, `-DMIR_WRAPPED="<name>"`, linked by `ld.lld -static`). `bin/<name>` finds the seed root as the directory two levels above its own path (`readlink` of `/proc/self/exe`), so the seed works wherever it is unpacked, and replaces itself by one `execve` with

```
<seed>/lib/ld-linux-x86-64.so.2 --library-path <seed>/lib --argv0 <seed>/bin/<name> <seed>/llvm/bin/<name> <arguments...>
```

in the environment `PATH=/usr/bin:/bin` followed by every `MIR_*`, `ASAN_OPTIONS` and `QEMU_LD_PREFIX` variable it was given, in the order given; nothing else of the caller's environment passes, so no `CPATH`, `LIBRARY_PATH`, `SOURCE_DATE_EPOCH`, `TMPDIR`, `LD_LIBRARY_PATH` or locale changes a seed program's output. The program runs under its own name (`--argv0`), which selects the driver mode of `clang` and `clang++`, the flavour of `lld` and the personality of the multi-call utilities. It refuses, with one line on standard error and status 127, an own path not of the form `<seed>/bin/<name>`, an argument and environment list beyond 2^18 entries, or a failed `execve`.

Because the loader is the process's executable, the driver takes `lib/` for its install directory. It therefore cannot find its resource directory or its linker by itself: every compile and link record of the lock names `-resource-dir=<seed>/llvm/lib/clang/23`, and every link record the linker's launcher by `--ld-path`. The links in `lib/` give a command that names neither the same answers the driver would otherwise find wrong: `lib/../lib/clang/23` is the real resource directory, and `lib/ld.lld`, `lib/ld64.lld` and `lib/lld-link` are the launchers. For the same reason the driver must compile in process: never pass `-fno-integrated-cc1`, and expect no crash reproducer, since a separate compiler process would be the loader.

`install.sh` checks that every launcher is static (no interpreter, no needed object), that each object in `lib/` carries its soname, that through the seed's loader every object a wrapped program loads is in `lib/` or `llvm/lib/`, and that every launcher but `llvm-dlltool` answers `--version`.

## The scripts

| Script | Run as | Does |
|---|---|---|
| `install.sh [--replace]` | the yard's user | Validates the sources, resolves the host objects the compiler loads, copies the trees and the objects, builds the launchers, checks them, writes `seed.lock` with `lock.sh`, and makes the seed read-only. Refuses if the seed directory holds a lock, unless given `--replace`; replaces an incomplete earlier installation (one with `install.record` and no lock); refuses a directory it did not make. |
| `runtimes.sh [--twice]` | the yard's user, inside `slot` | Builds the runtimes the cut lacks into the installed seed and rewrites `seed.lock`; below. `install.sh --replace` removes what it adds, so it runs again after every installation. |
| `lock.sh [--records]` | anyone | Prints the lock, or only its `file` and `symlink` records, to standard output. Prints nothing there on failure. The same seed gives the same lock: the date comes from `install.record`. |
| `verify.sh [--lock FILE]` | anyone | Recomputes the identity from the lock's lines, then every `file` and `symlink` record from the seed, and exits 1 at the first difference, naming it: a differing record, a path missing from the seed, or a path not in the lock. Use `--lock mir/boot/seed.lock` to check the seed against the repository. |
| `prove.sh` | the yard's user through `sudo` | The proof of self-containment, below. |
| `publish.sh` | the yard's user | Prepared, not run; below. |
| `witness.sh` | the yard's user through `sudo` | Installs the witness and prints `witness.lock`; below. |

Each takes `--seed DIR` (default `/home/fable/mir/seed`); `install.sh` also takes `--tapeout DIR` (default `/home/fable/tapeout`), and `runtimes.sh` `--source DIR` and `--build DIR`. The tapeout is only read. After an installation the order is `install.sh --replace`, `runtimes.sh --twice`, `prove.sh`, and the integrator commits the final `seed.lock`.

## seed.lock

Line-oriented UTF-8 text, one record per line, LF-terminated, words separated by single spaces, no time other than the one `date` record. Records appear in this order:

1. `seed 1`: the format version.
2. `name gf2-clang-23.1.7`.
3. `patchset <hex>`: the toolchain's own patch-set identity, the 64-digit value of `patchset` in `llvm/toolchain.json`.
4. `runtimes <tag> <asset> <sha256>`: from each runtime tree's `runtime-release.json`, its toolchain-cache tag, release asset and the asset's SHA-256; one record per distinct triple, sorted. `lock.sh` takes each value as the one string at a key of that name at any depth of the file and refuses anything but exactly one, naming the candidates.
5. `glibc-minimum <version>`: the highest `GLIBC_` version in the version-needs section of any ELF file under `llvm/bin/`, directly under `llvm/lib/` and under `lib/`, read with the seed's `llvm-readelf --version-info`; a needed `GLIBC_ABI_DT_RELR` counts as 2.36. `lock.sh` refuses a seed whose `lib/libc.so.6` does not define that version.
6. `hostlib <soname> <package> <version>`: per object in `lib/`, sorted by soname, the Debian package that owned its real file on the host (`dpkg -S`, by exact path, either spelling of merged `/usr`) and that package's version (`dpkg-query -W`) at installation; five records.
7. `source llvm-runtimes-23.1.7 <sha256>`: present once `src/llvm-runtimes-23.1.7/` exists; the SHA-256 of that tree's `file` and `symlink` records as they appear in this lock, each with its LF.
8. `date <UTC ISO-8601>`: the moment installation began, `YYYY-MM-DDTHH:MM:SSZ`.
9. The compiler records, below: `compiler`, `compiler-c`, `warnings`, `placement`.
10. The command words, below.
11. `gap <subject> <text>`: what the seed lacks, below.
12. `file <sha256> <size> <path>` per regular file and `symlink <path> <target>` per symbolic link, covering `llvm/`, `runtimes/`, `sysroots/`, `lib/`, `bin/` and, once it exists, `src/`, paths relative to the seed directory, in ascending byte order of path (`LC_ALL=C`). A path or target holds no white space, control character or backslash; the scripts refuse the seed otherwise. Directories, permission bits and times are not recorded.
13. `identity <sha256>`: the SHA-256 of the bytes of every preceding line, each with its LF, with the `date` line removed. It is the seed's identity and the compiler identity in every object key of `seedbuild`; a new installation of the same seed has the same identity.

### Compiler locks and the compiler records

`seed.lock` and `witness.lock` are compiler locks, and so will be `mir.lock`, written by `stages` from stage 1; `seedbuild --compiler <lockfile>` builds with the one named, and keys objects by its identity. Every compiler lock carries, besides its own records, four target-free records and the command words of each target it compiles for:

| Record | `seed.lock` | `witness.lock` |
|---|---|---|
| `compiler <path>` | `<seed>/bin/clang++` | `/usr/bin/g++-15` |
| `compiler-c <path>` | `<seed>/bin/clang` | — |
| `warnings <word>...` | `-Wall -Wextra -Werror` | none: the record has no words |
| `placement <word>...` | `-ffile-compilation-dir=/mir` | `-ffile-prefix-map=@VIEW@=/mir -fdebug-prefix-map=@VIEW@=/mir`, the builder substituting the view directory for `@VIEW@` |

`warnings` holds the warning words the builder adds for that compiler; the dialect's other words are the builder's own. `placement` holds the words that make every embedded path independent of the directory a build ran in: `seedbuild` compiles in a view directory with relative paths.

### The command words

Five kinds of record, each `<kind> <target> <word>...`:

| Record | Holds |
|---|---|
| `compile <target>` | The words of every compile command: target, sysroot, resource directory, and `-Wdate-time -Werror=date-time`, so that a time-dependent macro fails the compile. |
| `link <target>` | The words of every link command: target, sysroot, resource directory, the linker's launcher by `--ld-path`, the compiler runtime and unwinder choice, and the word that removes the build identifier or time stamp. |
| `compile-cxx <target>` | Added to `compile` for a program that uses the C++ library: `-nostdinc++` and `-isystem` for the libc++ headers of the target's runtime tree (its separate `__config_site` directory first, if it has one). |
| `link-cxx <target>` | Added to `link` for such a program: `-nostdlib++`, `-L` for the runtime tree's `lib/`, and `-l:libc++.a -l:libc++abi.a -l:libunwind.a`. |
| `link-sanitize <target>` | Added to `link` (with `-nostdlib++`, without `link-cxx`) for a program built with the address and undefined-behaviour sanitizers: `-fsanitize=address,undefined -fno-sanitize-recover=all`, then `-L` for the runtime tree's `lib/` and `-l:libc++abi.a -l:libunwind.a`, which the sanitizer runtimes' unwinding and exception references need. Present for `x86_64-linux`, and for `aarch64-linux` once the seed holds its sanitizer runtime. |

They are separate because a link option in a `-c` command is an unused argument and `-Werror` turns it into an error; for the same reason `--ld-path` is only in `link` records. The program is named by the `compiler` and `compiler-c` records; it is not a word of these. Every path is absolute under `/home/fable/mir/seed`. The words may precede the inputs, since `lld` resolves archive members independently of their position. A C++ link through `bin/clang++` that uses no C++ library adds `-nostdlib++`; `seedbuild` does, since the MIR dialect has no library.

| Target | `compile` | `link` |
|---|---|---|
| `x86_64-linux` | `--target=x86_64-unknown-linux-gnu --sysroot=<seed>/sysroots/linux-x64 -resource-dir=<seed>/llvm/lib/clang/23 -Wdate-time -Werror=date-time` | the first three, `--ld-path=<seed>/bin/ld.lld --rtlib=compiler-rt --unwindlib=none -Wl,--build-id=none` |
| `aarch64-linux` | the same over `linux-arm64` and `aarch64-unknown-linux-gnu` | the first three, `--ld-path=<seed>/bin/ld.lld --rtlib=compiler-rt --unwindlib=none -Wl,--build-id=none`; `--rtlib=libgcc` in a seed without the AArch64 compiler-rt |
| `x86_64-macos`, `aarch64-macos` | `--target=<arch>-apple-macos13 -resource-dir=<seed>/llvm/lib/clang/23 -Wdate-time -Werror=date-time` | `--target=<arch>-apple-macos13 -resource-dir=… --ld-path=<seed>/bin/ld64.lld -fuse-ld=lld -nostdlib <builtins archive>` |
| `x86_64-windows`, `aarch64-windows` | `--target=<arch>-pc-windows-msvc -resource-dir=… -mno-incremental-linker-compatible -fms-omit-default-lib -Wdate-time -Werror=date-time` | `--target=<arch>-pc-windows-msvc -resource-dir=… --ld-path=<seed>/bin/lld-link -fuse-ld=lld -nostdlib -Wl,/Brepro <builtins archive>` |

The Linux records have `compile-cxx` and `link-cxx` companions over `runtimes/linux-x64` and `runtimes/linux-arm64`; the macOS and Windows records have none, because the seed holds no C++ runtime for them. On every Linux link the compiler runtime is compiler-rt and there is no unwinder (`--rtlib=compiler-rt --unwindlib=none`). The ELF links name only `--ld-path`; the Mach-O and COFF links keep `-fuse-ld=lld` beside it, because only that word tells the driver the linker is lld, which changes the arguments it passes to `ld64.lld` and `lld-link`. macOS and Windows have no SDK: the builder's `-nostdinc` keeps every system header out, and `-nostdlib` links only the inputs given, which are the builtins archive, by absolute path, once `runtimes.sh` has built it, and MIR.Core's `.tbd` stubs on macOS or, on Windows, import libraries made from MIR.Core's `.def` files with `bin/llvm-dlltool`. `-mno-incremental-linker-compatible` stops the compiler writing the time into COFF objects, which it does by default for the MSVC environment; `-fms-omit-default-lib` stops it naming `libcmt` as a default library in every object; `/Brepro` is `lld-link`'s option for a time stamp derived from content (`--no-insert-timestamp` belongs to the MinGW driver, which these targets do not use).

### Outline atomics on AArch64 Linux

The AArch64 Linux baseline is Armv8.0-A, so the compiler calls the `__aarch64_*` outline-atomics helpers for atomic operations. Those helpers are MIR.Core's own, hidden, in the manner of STXlib's `outline_atomics_aarch64.cpp`. A link must never pull compiler-rt's helpers from the builtins archive, nor with them `__aarch64_have_lse_atomics` and the constructor that sets it from `getauxval`. The seed's own AArch64 sanitizer runtimes are built with `-mno-outline-atomics` so that they never reach them, and `prove.sh` requires that no AArch64 proof program, plain or sanitized, contains `__aarch64_have_lse_atomics`.

### The gaps

`gap aarch64-linux`: written only while the AArch64 compiler-rt or its sanitizer runtime is absent; `lock.sh` decides by the presence of the files at lock time, and refuses a per-target directory holding only part of the builtin or the sanitizer files. `gap <arch>-macos` and `gap <arch>-windows`: the command words are not yet exercised; the seed holds no SDK or C++ runtime for these targets, and holds compiler-rt's builtins only once `runtimes.sh` has run; `___chkstk_darwin` on macOS is libSystem's and `__chkstk` and `_fltused` on Windows are the MSVC runtime's, not builtins, so a link that needs them needs a definition from MIR. `gap host`: the seed's own programs run only on x86-64 Linux, on the loader and libraries carried in `lib/`. `lock.sh` refuses to write the gaps if the resource directory holds compiler-rt below a directory it does not know (the two Linux per-target directories and the directories of the four builtins archives the driver names). A gap is recorded, never worked around.

## The proof of self-containment

`prove.sh`, through `sudo`, shows that the seed needs nothing of the host but the kernel:

1. Outside any namespace the unwrapped `llvm/bin/clang-23` starts, so the host objects it loads are present.
2. In a private mount namespace (`unshare --mount --propagation private`) one `mount --fstab <list> --all` process covers `/usr/lib`, `/usr/lib64`, `/lib` and `/lib64`, and `/usr/local/lib` and `/usr/libexec` where they exist, each by its real path once (a merged-`/usr` link is covered through its target) with an empty directory. That process has loaded its own libraries before its first mount; after it, no shared library of the host is reachable, and the host's loader `/lib64/ld-linux-x86-64.so.2` is absent.
3. There the unwrapped `clang-23` must fail to start.
4. There `bin/clang++` compiles, with the lock's `compile` words, `-Werror -O2 -c`, and links, with its `link` words, `-Werror -nostdlib++`, for `x86_64-linux` and `aarch64-linux`, the program `int main(int argc, char **) { return 40 + 3 * argc; }`; when the seed holds the AArch64 sanitizer runtime, it also compiles both targets with `-fsanitize=address,undefined -fno-sanitize-recover=all -O1` and links them with the `link` and `link-cxx` words. Each result is read there with `bin/llvm-readelf`. The namespace's shell runs only bash builtins, the static launchers and what they start through the seed's loader.
5. After the namespace has ended, since the results are dynamically linked: each must have the right machine and need no shared C++ library or unwinder; no AArch64 result may contain `__aarch64_have_lse_atomics` (`bin/llvm-nm`); the x86-64 programs run natively and the AArch64 programs under `qemu-aarch64` (the static build if installed) with `QEMU_LD_PREFIX=<seed>/sysroots/linux-arm64`, the sanitized one with `ASAN_OPTIONS=detect_leaks=0`, since the leak checker stops the world through `ptrace`, which user-mode emulation does not provide; each must return 49 for two arguments.

Every step is printed; the first failure ends the run with status 1. The compiles run as root inside the namespace, where no other program could start; the runs are made as the invoking user.

## The added runtimes

The owner's toolchain ships compiler-rt for `x86_64-unknown-linux-gnu` only. `runtimes.sh` builds the rest into the installed seed, from source that becomes part of the seed, so that the runtimes are rebuilt from the seed alone.

Provenance: the source is `/home/fable/crossgal/llvm-src/` on the build host, a runtimes subset of llvm-project 23.1.7 (`cmake/`, `compiler-rt/`, `libc/`, `libcxx/`, `libcxxabi/`, `libunwind/`, `llvm/cmake`, `runtimes/`, `third-party/`; not a git checkout), whose `cmake/Modules/LLVMVersion.cmake` sets 23.1.7, which the script checks. It is copied by content (`rsync -rlpc --delete`) to `src/llvm-runtimes-23.1.7/`, compared with its origin, and recorded by the lock's `file`, `symlink` and `source` records.

AArch64 Linux: compiler-rt is configured through `src/llvm-runtimes-23.1.7/runtimes/` (`LLVM_ENABLE_RUNTIMES=compiler-rt`) for `aarch64-unknown-linux-gnu` with `CMAKE_SYSTEM_NAME=Linux`, the launchers `bin/clang`, `bin/clang++`, `bin/llvm-ar`, `bin/llvm-ranlib`, `bin/llvm-nm` and the other binary utilities as tools, `CMAKE_SYSROOT` at `sysroots/linux-arm64`, `LLVM_ENABLE_PER_TARGET_RUNTIME_DIR=ON`, `COMPILER_RT_DEFAULT_TARGET_ONLY=ON`, the builtins, the crt objects and the sanitizers on with `COMPILER_RT_SANITIZERS_TO_BUILD=asan;ubsan_minimal` (compiler-rt builds `lsan` and the standalone `ubsan` with any sanitizer, which `-fsanitize=undefined -fno-sanitize-recover=all` uses), and XRay, libFuzzer, profile, memprof, ORC, contextual profiling, GWP-ASan and the tests off. Every compile carries `-resource-dir=<seed>/llvm/lib/clang/23`, `-ffile-prefix-map=<seed>/src/llvm-runtimes-23.1.7=/llvm-runtimes-23.1.7`, `-ffile-prefix-map=<build>=/aarch64-runtime` and `-Wdate-time -Werror=date-time`, and every C and C++ compile `-mno-outline-atomics`; every link `--ld-path=<seed>/bin/ld.lld --rtlib=libgcc --unwindlib=none -Wl,--build-id=none`, since configuration links test programs before any AArch64 compiler-rt exists, and `-L` for `runtimes/linux-arm64/lib` with `-stdlib=libc++` on C++ commands, so that a C++ link resolves the seed's libc++ and never the sysroot's libstdc++. The sanitizer runtimes are compiled by compiler-rt with `-nostdinc++` and link no C++ library (`SANITIZER_CXX_ABI=none`); the C++ ABI references of their C++ parts (`asan_cxx`, `ubsan_standalone_cxx`) are resolved when a program links, by `libc++abi.a`. Only the static runtimes the driver links are built and installed: `llvm/lib/clang/23/lib/aarch64-unknown-linux-gnu/` is replaced as a whole by exactly `libclang_rt.builtins.a`, `clang_rt.crtbegin.o`, `clang_rt.crtend.o`, `libclang_rt.asan.a`, `libclang_rt.asan_cxx.a`, `libclang_rt.asan_static.a`, `libclang_rt.ubsan_standalone.a`, `libclang_rt.ubsan_standalone_cxx.a`, and a `.syms` file beside each of these whose x86-64 counterpart has one.

macOS and Windows builtins: compiler-rt's CMake cannot configure a Darwin builtins build without an SDK (it asks `xcrun` for one), and a second mechanism for Windows would be one more to keep, so `runtimes.sh` compiles the builtins sources directly with the seed for `x86_64-apple-macos13`, `aarch64-apple-macos13`, `x86_64-pc-windows-msvc` and `aarch64-pc-windows-msvc`. The sources are fixed lists in the script, taken from compiler-rt's `lib/builtins/CMakeLists.txt`: its portable C sources (the generic set, the quad-precision set, the two bfloat16 conversions, and on x86-64 macOS the x87 80-bit set), less those that need a C library or system headers (`atomic.c`, `clear_cache.c`, `emutls.c`, `enable_execute_stack.c`, `eprintf.c`, `gcc_personality_v0.c`, `int_util.c`, `os_version_check.c`, `trampoline_setup.c`, `apple_versioning.c`, `cpu_model/`) and less the assembly overrides, which compiler-rt itself omits for the MSVC environment; `fp_mode.c` is `i386/fp_mode.c` on x86-64 macOS, `aarch64/fp_mode.c` on AArch64 and the generic one on x86-64 Windows. `int_util.c`'s abort hook `__compilerrt_abort_impl`, called only by the overflow-trapping helpers, is replaced by a generated `mir_abort.c` that executes a trap. The script refuses before writing anything if a listed source is absent. Each source is compiled with `--target=<triple> -resource-dir=<seed>/llvm/lib/clang/23 -std=c11 -O2 -ffreestanding -nostdlibinc -fno-builtin -fvisibility=hidden -fomit-frame-pointer -fno-stack-protector -fno-lto -fno-sanitize=all -DVISIBILITY_HIDDEN -DCOMPILER_RT_HAS_FLOAT16`, the source and build directories mapped to fixed names and `-Wdate-time -Werror=date-time`, on Windows with `-mno-incremental-linker-compatible -fms-omit-default-lib`, and archived in sorted order by `bin/llvm-ar` with `--format=darwin` or `--format=coff` and `qcsD`. Each archive must define the 128-bit integer helpers (`__udivti3`, `__umodti3`, `__divti3`, `__modti3`, `__muloti4`, `__floattidf`, `__fixdfti`). The driver names one universal archive for both macOS architectures (`lib/darwin/libclang_rt.osx.a`); the script asks it with `-print-libgcc-file-name --rtlib=compiler-rt` for each target and, when the two macOS names are one, joins the two thin archives with the seed's `llvm-lipo`. With `--twice` every archive is built a second time into an empty directory and must be byte-identical. Each directory below the resource directory's `lib/` that holds an archive is replaced as a whole by exactly the archives the driver names there, and the script prints each with its SHA-256.

The build runs in `/home/fable/mir/seed-build/runtimes/`, outside the seed, with `ninja -j "$MIR_JOBS"`, and is removed afterwards; a failure leaves it for inspection. The seed stays read-only except while a step writes: the seed directory and `src/` while the source is copied and `seed.lock` replaced, the resource directory's `lib/` while a runtime is installed. At the end `lock.sh` rewrites `seed.lock`, now with `--rtlib=compiler-rt` in `link aarch64-linux`, the `link-sanitize aarch64-linux` record, the builtins archives in the macOS and Windows `link` records, and the `source` record, and the whole seed is made read-only again. The integrator commits the new `seed.lock` and runs `prove.sh` again.

## Publication

The seed exists only on the build host and is published nowhere. `publish.sh` prepares its publication and performs none: it verifies the seed, packs `bin`, `install.record`, `lib`, `llvm`, `runtimes`, `seed.lock`, `src` and `sysroots` into `mir-seed-<first 16 hex of identity>.tar.zst` under `/home/fable/mir/publish/<tag>/` with `tar --format=posix --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --pax-option=exthdr.name=%d/PaxHeaders/%f,delete=atime,delete=ctime` and `zstd -19 -T1`, writes each archive's SHA-256 beside it, and prints the `gh release create mir-seed-<16 hex> --repo malkuth-software/stx_build` command with the archives, their hash files and the lock attached. If the archive reaches 2 GiB it is replaced by one archive per top-level folder and one for the two root files. Unpacked anywhere the launchers run; unpacked into `/home/fable/mir/seed`, where the lock's words point, the archive passes `verify.sh`. Publication is the owner's decision, brought by the Coordinator; the command is run only on that ruling.

## The witness

`witness.sh`, through `sudo`, installs `g++-15` at the pinned version (15.2.0-16ubuntu1 by default, `--version` to change it) with `apt-get install --no-install-recommends g++-15=<version>`, after a simulation that refuses the unversioned `gcc`, `g++`, `cpp` and `c++` packages, and requires that `/usr/bin/cc`, `c++`, `gcc`, `g++` and `cpp` are unchanged afterwards. It runs no `apt-get update`; a version missing from the package lists is a refusal naming the versions present. It then prints `witness.lock`:

1. `witness 1`.
2. The compiler records: `compiler /usr/bin/g++-15`; `warnings` with no words; `placement -ffile-prefix-map=@VIEW@=/mir -fdebug-prefix-map=@VIEW@=/mir`; `compile x86_64-linux --sysroot=<seed>/sysroots/linux-x64 -Wdate-time -Werror=date-time`; `link x86_64-linux --sysroot=<seed>/sysroots/linux-x64 -fuse-ld=bfd -nostdlib++ -static-libgcc -Wl,--build-id=none`. GCC takes no `--target` and compiles for the host only, so the witness has words for `x86_64-linux` alone; the seed's sysroot gives it the same glibc and crt objects as the seed's links, `-static-libgcc` keeps the shared unwinder out, and the linker is the pinned binutils' `ld`.
3. `package <name> <version>` for `g++-15`, `gcc-15`, `cpp-15`, `libstdc++-15-dev`, `libgcc-15-dev`, `binutils` and the closure of their `Depends` and `Pre-Depends` over installed packages, names as `dpkg-query` spells them (`${binary:Package}`, with the architecture for multi-arch packages), sorted.
4. `file <sha256> <size> <path>` for every regular file those packages own that exists (`dpkg -L`, symbolic links and absent files omitted), sorted by path, the path being the rest of the line.
5. `identity <sha256>` over the preceding lines.

The witness's scope is x86-64 Linux on the build host: a stage 1 built by it builds a stage 2 for x86-64 Linux, which must equal the seed's stage 2 for the same target. Nothing else is done with the witness until the `witness` module of the plan begins.
