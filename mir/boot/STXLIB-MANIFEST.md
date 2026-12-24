# STXlib's manifest: what each construct of its CMake build becomes

Status: draft, 2026-12-24, for MIR.Boot's integrator and the Coordinator. It accompanies `mir.toml` at the root of STXlib's tree, branch `mir/manifest` (commit `4803b832`, over the pin `0b2c5d50`), which describes `stxlib_state`, `stxlib_boundary` and the part of `stxlib_algorithms` MIR stands on as the libraries `state`, `boundary` and `algorithms` of the package `stxlib`, with two libraries of headers only, `c_overrides` and `windows_crt`, beneath them, in format 1 of `planning/MANIFEST.md` with the Coordinator's rulings of 2026-12-24 (FOUNDATION.md rulings 26 to 29). Line numbers are those of STXlib's `CMakeLists.txt` at `0b2c5d50`. No reader reads the manifest yet; it was checked against the specification by reading, line by line.

## Inputs

- The owner, relayed by the Coordinator: "stxlib's designed to run inside a membrane. we also run inside that membrane. this allows us to override lots of things very intelligently, and to transparently and intelligently insert upgrades later over functions in our own libc."
- `planning/FOUNDATION.md` (rulings 17, 26 to 29); `planning/MANIFEST.md` (format 1); `studies/mir-on-stxlib.md` sections 5.2 and 6; `planning/briefs/boot.md` 3.3 and 3.4.2; STXlib's `AGENTS.md` and `CMakeLists.txt` at the pin.
- The Coordinator's rulings 1 to 5 on format 1 for this piece, and his three rulings of 2026-12-24 on the policy table and the layers, quoted in "Settled by the Coordinator" below.
- R20 as MIR.Core's integrator committed it on STXlib's branch `mir/math-variants`, `f674b3b2` (not yet built): the selectors under `src/algorithms/math/variants/`, the shared texts `<kernel>.inc`, `dispatch.inc` and `constants.inc`, the variant headers `variant_v128.hpp`, `variant_avx2_fma.hpp` and `variant_native.hpp`, `flush.cpp` unchanged, and the committed `src/core/managed_thread_shape.hpp` holding plain `inline constexpr` values 64 and 256. The R20 files exist on that branch, not on `mir/manifest`, which stays at the pin; the manifest names them as they will be when the two branches meet.
- The header lists were computed by following every `#include "..."` from the listed sources and from the header-only headers MIR needs (`heap`, `search`, `inline_vector`, `ascii`, `std_allocator`, `unique`, `shared`, `unique_callback`), resolved as the compiler resolves a quoted include: the includer's directory, then `include/`, then `src/`. Every include of every branch of a conditional was followed, so the lists may hold a header that one target never reads; none is missing that a listed source names. The algorithms' lists were computed again over R20's tree at `f674b3b2`.

## How the manifest is laid out

**The public headers** are split among the three libraries by one rule: each header is declared once, on the lowest library whose sources reach it. A header no source of the three reaches, but which MIR needs, goes to the lowest library that covers every header it includes. Every header's own includes then lie in its library or below, so the lower triangle holds: `algorithms` uses `boundary`, which uses `state`. The state declares 21 headers (`types`, `view`, `text_view`, `result`, `error`, `fail_fast`, `require`, `casts`, `callback`, `gate`, `inline_vector`, `ascii` and the shadow and tracing headers); the boundary 51 (memory, containers, files, threads, processes, io, the vocabulary and the header-only `heap`, `search`, `std_allocator`, `unique`, `shared`, `unique_callback`); the algorithms 12 (`calendar`, `crc32c`, `frozen_map`, `hash`, `hash_map`, `json`, `json_tape`, `math`, `numeric_text`, `ordered_map`, `random`, `simd`). No public header includes a header under `src/`.

**The internal headers** are every header under `src/` that the sources include, by its path below `src/` or by a name relative to the including file: 17 on the state, 49 on the boundary (with `src/core/managed_thread_shape.hpp`), 70 on the algorithms (with R20's `.inc` texts and variant headers). None is a private include in a `sources` list. Under R20 the selectors in `variants/` include their kernel text and variant header as `"algorithms/math/<name>"`, the kernel texts include their helpers by relative names (`"kernel_support.hpp"`), and `flush.cpp`, a source, includes `"variant_functions.hpp"` relatively too; one file reached both ways can be declared only once (`duplicate-path`), so it is an internal header, and the engine must stage internal headers at their package paths beside the sources, so that a relative include from a source or from another internal header resolves as it does in CMake's build, where everything compiles in place.

**The membrane's layer** is the library `c_overrides`: `system_headers = [{ tree = "src/hosted/c_library/include", place = "first" }]`, unconditioned, a tree so that an override the owner adds to that directory joins without an edit. **The Windows own runtime's C library and Windows API headers** are the library `windows_crt`, `when = { os = "windows" }`, with `system_headers` `src/hosted/windows/crt/include` then `src/hosted/windows/api/include`, both `place = "c_library"`, in the order `cmake/windows-msvc-own.cmake` gives them (:46-49, :233-234, :253-254: libc++, the resource headers, the C library's, the API's). The state uses both, `uses = ["c_overrides", { ref = "windows_crt", when = { os = "windows" } }]`, so every library above it and every consumer takes them through its closure. One library, one place.

**Libraries of headers only.** `c_overrides` and `windows_crt` hold no source and no public header: `sources = []` and `headers = []` are written, so that no conventional tree applies, and each holds only its `system_headers`. Format 1's `empty-target` (MANIFEST.md 3.13: "A target whose sources and headers resolve to nothing on every target is `empty-target`") would refuse both as the text stands. The amended text must count `system_headers` and `internal_headers` among what a library holds; this draft assumes it does.

## Every construct, against the manifest text

### Sources (study 6.1)

| Construct | CMake | Manifest |
|---|---|---|
| `stx_minmallocpp`: `state.cpp`, `state_calls`, `allocator`, `heap`, `region`, and the host family's `minmallocpp_os_*.cpp` | :570-584 | state `sources`, conditioned on `instrument = ["none", "profile"]` and, for the OS layer, `os` |
| The host backend `src/state/allocator.cpp` in place of the four, CMake's choice in sanitizer builds | :510-516, :593-595 | state `sources`, `instrument = ["address_undefined", "thread"]`: CMake's automatic switch exactly, so a sanitized request needs no setting |
| Thread-exit hook and stack bounds of the host family | :596-609 | state `sources`, `os = "windows"` or `os = ["linux", "macos"]` |
| Tracing off: `untraced.cpp` | :699-702 | state `sources`, unconditioned |
| Outline-atomics helpers on AArch64 Linux | :421-447, :727-729 | state `sources`, `when = { os = "linux", arch = "aarch64" }`. CMake also adds the same object to the boundary and the algorithms (:1121-1123, :1513-1515) for shared modules; a path is declared once, and in a static link the state's archive serves every image |
| `src/core` (46 sources), `c_library.cpp`, `cxx_runtime/{clocks,current_exception}.cpp` | :813-862 | boundary `sources`, unconditioned, in CMake's order |
| POSIX (18), macOS (4), Linux (4), Windows (22) | :876-904, :978-1013 | boundary `sources`, `os = ["linux", "macos"]`, `"macos"`, `"linux"`, `"windows"` |
| I/O backend: IOCP; POSIX handle calls with epoll or kqueue | :1014-1035 | boundary `sources`, by `os` |
| Display surface: the Linux framebuffer pair, else `surface_unsupported.cpp` | :1036-1065 | boundary `sources`: the pair `when = { os = "linux", features = { surface = "framebuffer" } }`; `surface_unsupported.cpp` `when = { features = { surface = "unsupported" } }` (the Coordinator's ruling 3) |
| The algorithm subset of section 5.2 | :1397-1501 | algorithms `sources`, in CMake's order |
| Math kernels twice on x86-64 (v128 into the library, avx2_fma as an object set appended to it), once on AArch64 (native) | :1309-1328, :1347-1351, :1548-1567 | R20: algorithms `sources` `variants/<kernel>_v128.cpp` (13), `variants/constants_v128.cpp`, `variants/dispatch_v128.cpp` `when arch x86_64`; the `_native` selectors `when arch aarch64`; `flush.cpp`; and the 13 `variants/<kernel>_avx2_fma.cpp` `when arch x86_64` last, where CMake's object set lands in the archive. Each marked `# R20 (mir/math-variants f674b3b2)` |

### Include directories and definitions (study 6.2, and more found in `CMakeLists.txt`)

| Construct | CMake | Manifest |
|---|---|---|
| Public `include/` | :730-733, :1125-1128, :1528-1531 | each library's exhaustive `headers` |
| Private `src/` | :734-735, :1129-1130, :1532-1533 | `internal_headers` on each library |
| The generated directory, boundary only | :1104, :1131 | gone: R20 commits `src/core/managed_thread_shape.hpp`, an internal header of the boundary |
| `src/hosted/c_library/include` SYSTEM BEFORE, PUBLIC on the state | :736-742 | the library `c_overrides`, `system_headers` `place = "first"`, used by the state |
| The Windows own runtime's C library and API headers after libc++ and the resource headers | `cmake/windows-msvc-own.cmake`:46-49, :233-234, :253-254 | the library `windows_crt`, `when os windows`, `system_headers` `place = "c_library"`, used by the state on Windows |
| Math region switches, 0, 0, 0, 0, 1, every STXlib target | :1336-1346 | state `public_defines`, by ruling 5, so that `include/stxlib/math.hpp` means the same in every consumer |
| `STXLIB_FLOAT_CHECKS` in Debug | :327 | outside: no profile of format 1 is a Debug build, and `debug` is not a condition slot |
| `STXLIB_SHADOW`, `STXLIB_ALLOCATION_TAGS`, `STXLIB_LOCK_CHECKS` in sanitizer builds (AUTO) | :111-157, :262-263, :751-754, :1133-1137, :1543 | `defines` `when = { instrument = ["address_undefined", "thread"] }`: SHADOW and TAGS on the state, all three on the boundary, SHADOW on the algorithms, as CMake places them |
| `STXLIB_ALLOCATION_TAGS` whenever the host backend is chosen | :528-530 | the sanitizer entry above: the host backend is chosen exactly in sanitizer builds |
| libc++ hardening (`_LIBCPP_HARDENING_MODE_EXTENSIVE`, `_GLIBCXX_ASSERTIONS`) in sanitizer builds. Not in the study | :159-187 | `defines` on all three, `when instrument` as above |
| `STXLIB_STATE_SHARED` public and `STXLIB_STATE_BUILDING` | :711-713, :751-752 | outside: MIR's state is static |
| `STXLIB_STATIC_CXX_RUNTIME` | :757-758, :1146-1147 | outside: STXlib's own exception runtime is built only with `STXLIB_EXCEPTIONS=ON` (:635) |
| `STXLIB_NO_EXCEPTION_RECORDER`, public on the boundary | :1149-1153 | boundary `public_defines` |
| `STXLIB_SURFACE_UNSUPPORTED` on Linux without the framebuffer | :1133-1134 | boundary `defines`, `when = { os = "linux", features = { surface = "unsupported" } }` |
| `STXLIB_CRC32C_DISPATCH=1` on `crc32c.cpp` | :1545-1547 | algorithms `defines`, target-wide (ruling 5): only `crc32c.cpp` reads it; `include/stxlib/crc32c.hpp` names it in a comment only |
| `STXLIB_OWN_MSVC_RUNTIME` on `current_exception.cpp` and `managed_thread.cpp` | :863-869 | boundary `defines`, `when = { os = "windows" }` (ruling 5): only those two sources read it |
| `STXLIB_MATH_VARIANT`, `STXLIB_MATH_DISPATCH_X86`, `STXLIB_MATH_AVX2_FMA` | :1548-1566 | none: R20's variant headers fix them in each selector's own text, `variant_v128.hpp` the dispatch switch with the v128 variant |
| `_GNU_SOURCE` (Haiku), `__USE_MINGW_ANSI_STDIO=0` (MinGW), `_LIBCPP_DEBUG_RANDOMIZE_UNSPECIFIED_STABILITY` (test builds) | :76-78, :338-340, :353-376 | outside: none of those hosts or builds is MIR's |
| `STXLIB_STATE_PRIVATE`, the fixed-region definitions, `STXLIB_XML_BOUNDED_ONLY`, `STXLIB_FFT_CHECKED_LANES` | :483-491, :542-569, :1394-1395, :1522-1527 | outside: options off in MIR's configuration, or libraries outside the subset |

### Flags (study 6.3)

No compile word appears in the manifest. Every word below comes from seedbuild's policy table (`mir/boot/MANIFEST.md` 3.3), keyed on `rules`, `exceptions`, `instrument`, the language of the source's extension and the target. `house` is exactly what `CMakeLists.txt` sets at the pin, transcribed (the Coordinator's ruling 2).

| Construct | CMake | Policy row |
|---|---|---|
| `-std=c++20` | :10-12, :743, :1132, :1534 | package, C++ |
| `-ffp-contract=off -fno-fast-math` | :300-310 | strict arithmetic, every compile of every kind under any `rules`: MIR's rule, not a word of `house` |
| `-fno-math-errno` | :309 | `house` |
| `-fstack-protector-strong` | :311-323 | `house` |
| `-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wthread-safety`, with `-Werror=thread-safety -Werror=dangling` | :274-299 | `house`: the warning set as warnings, thread-safety and dangling as errors, as CMake sets them |
| `-fno-exceptions` on every source; the recorder's two sources `-fexceptions` only with `STXLIB_EXCEPTIONS=ON` | :265-272, :391-394, :1149-1150 | `exceptions = false`, C++; `exception_shadow.cpp` and `optional_copy.cpp` are ordinary boundary sources |
| Hidden visibility and inlines | :782-785, :1167-1170, :1536-1539 | `house`: `-fvisibility=hidden`, and `-fvisibility-inlines-hidden` for C++ |
| Position-independent code | :782-785, :1167-1170, :1536-1539 | `house`, Linux and macOS: `-fPIC`; CMake spells nothing for PE |
| `-fno-omit-frame-pointer` on Windows arm64 | :397-419 | package, `aarch64-windows`: a row keyed on the target, not a word of `house` |
| `-fno-omit-frame-pointer` in shadow builds | :1139-1145, :1535 | package, `instrument` other than `none`: a row keyed on the slot, not a word of `house` |
| `-funwind-tables` or `-fasynchronous-unwind-tables` | :759-768 | outside: own exception runtime only |
| `-fno-semantic-interposition` | :791-810 | outside: a shared state only |
| `-mllvm -disable-postra-machine-sink` where the LLVM 23 package is unpatched | :96-109 | outside: the seed is the gf2 package, which carries the fix (:98) |
| `-fstx-trace`, `-mgeneral-regs-only`, `-fno-stx-trace`, `-Wno-unused-command-line-argument` on `.S` | :660-698, :1154-1164 | outside: tracing and the own exception runtime are off |
| Integer checks | :84-94 | outside |

`seedbuild policy --kind package --rules house --exceptions false --instrument none --language cpp --target x86_64-linux` prints these words, and the fixture tests compare them with the transcription.

### Libraries linked (study 6.4)

| Construct | CMake | Manifest |
|---|---|---|
| Threads on Linux | :756, :786-789, :1171 | state `link`, `{ system = "pthread", when = { os = "linux" } }` |
| `CMAKE_DL_LIBS` on glibc | :1198-1202 | boundary `link`, `{ system = "dl", when = { os = "linux", features = { c_library = "glibc" } } }` |
| `-l:libgcc_s.so.1` ahead of libc++, libc++ on glibc without the own exception runtime | :1203-1232 | boundary `link_words`, the same linker words `when = { os = "linux", features = { c_library = "glibc" } }`: MIR always links libc++, so the probe's answer is fixed |
| `-z,nodelete` | :777-781 | outside: a shared state only |
| libSystem on macOS | implicit | state `link`, `{ system = "System", when = { os = "macos" } }`. Boot's brief pins a text stub of libSystem in the seed (3.2); how the engine binds `system = "System"` to it is the engine's |
| Windows: `bcrypt shell32 ole32 kernel32 mincore synchronization ws2_32 advapi32`, kernel32 before mincore | :1178-1197 | boundary `link`, `.def` entries from `src/hosted/windows/api/lib/` in that order, kernel32 from `lib/arm64/` on AArch64 |
| The own-runtime target: STXlib's C library, startup and C++ runtime, libc++ 23 static against STXlib's own headers, `-nostdinc`, `-nostdlib /NODEFAULTLIB` | `cmake/windows-msvc-own.cmake` | its headers are `windows_crt`; its libraries and libc++ are not in this manifest (see "Outside the three libraries") |

### Configure-time generation and probes (study 6.5)

| Construct | CMake | Manifest |
|---|---|---|
| `stxlib_generated/managed_thread_shape.hpp` (`build_slot_count`, `build_slot_mib`) | :1072-1119 | R20: the committed `src/core/managed_thread_shape.hpp`, internal header of the boundary, values 64 and 256, STXlib's defaults. FOUNDATION.md ruling 17 called for a generate step; R20 replaces it with a committed file, so the manifest has no step |
| glibc against musl | :49-60 | feature `c_library`, default `glibc` |
| libc++ for the test randomizer | :353-367 | outside (test builds) |
| Windows arm64 | :410-419 | the target `aarch64-windows`, through the policy table's frame-pointer row |
| `-fstx-trace` | :671-672 | outside (tracing off) |
| `-fno-semantic-interposition` | :800-801 | outside (shared state) |
| The Linux framebuffer headers | :1049-1062 | feature `surface`, default `unsupported` |
| libc++ on glibc | :1216-1222 | fixed: MIR links libc++ |
| The `gf` banner | :103-109 | outside: the seed is gf2 |
| The allocator default (host under sanitizers) | :510-516 | no feature: `stx_minmallocpp` under `instrument` none or profile, the host backend under address_undefined or thread |
| Every other generated file (tables `.inc`, `detail/ic/*.hpp`, `*_ic_checks.hpp`) | committed | ordinary headers and internal headers; `src/zones/zone_data.inc`, `pow5_table.inc` and the `_ic_checks.hpp` files appear in the lists |

## What depends on R20 (`mir/math-variants` `f674b3b2`)

1. `src/core/managed_thread_shape.hpp`, committed, plain `inline constexpr` values, included by `managed_thread.cpp` as `"core/managed_thread_shape.hpp"`; an internal header of the boundary. Its values are STXlib's defaults for native targets, 64 slots of 256 MiB (:1086-1088), which MIR follows.
2. The math kernels: the shared texts `<kernel>.inc` for the 13 kernels, `dispatch.inc` and `constants.inc`, and the variant headers `variant_v128.hpp`, `variant_avx2_fma.hpp` and `variant_native.hpp`, all internal headers of the algorithms; the selectors `variants/<kernel>_v128.cpp`, `_avx2_fma.cpp` and `_native.cpp`, `variants/dispatch_v128.cpp` and `dispatch_native.cpp`, `variants/constants_v128.cpp` and `constants_native.cpp`; `flush.cpp` unchanged. x86-64 compiles the 13 v128 kernels, constants and dispatch in v128, `flush.cpp` and the 13 avx2_fma kernels; AArch64 the 13 native kernels, constants and dispatch in native, and `flush.cpp`. The manifest defines neither the variant nor `STXLIB_MATH_DISPATCH_X86`; `variant_v128.hpp` fixes both for the v128 selectors.

## How a MIR program takes the layer (FOUNDATION.md ruling 29)

In the `mir-program` kind the qualifier `stxlib` is admitted in `uses` and names a library of STXlib's package, for example `uses = ["stxlib.algorithms"]`. The builder resolves it from STXlib's own manifest, and its program table gains STXlib as row 0, the parent every program may name. A MIR module's closure then holds STXlib's libraries: their public headers, their `system_headers`, their `public_defines` and their link entries reach every MIR compile and image whose closure holds them, so every MIR program takes the membrane's layer, `c_overrides` with STXlib's `math.h` first, and on Windows the runtime's headers of `windows_crt`, through its dependence on STXlib (the state uses both) and through nothing else. `internal_headers`, `rules` and `exceptions` stay STXlib's. STXlib's commit is pinned in stx_build's `mir-lock.json` as the repository entry `stxlib`, which MIR.Core's integrator moves.

The library a MIR module uses follows the lower triangle (algorithms uses boundary uses state):

| A MIR module that needs | `uses` |
|---|---|
| any container or index (`hash_map`, `ordered_map`, `frozen_map`), JSON, hashing, numeric text, the SIMD level, randomness or STXlib's mathematical kernels: in practice every program, MIR.Core's `number`, `test` and `finding` and every program from MIR.Base up | `"stxlib.algorithms"` |
| only the vocabulary, results and errors, the allocator, vectors and buffers, text, paths and files, threads, waits, child processes, clocks and the environment: for example MIR.Core's `cli` | `"stxlib.boundary"` |
| nothing beyond the state's headers | no MIR module: `include/stxlib/gate.hpp` is the state's but means what `STXLIB_NO_EXCEPTION_RECORDER`, a boundary definition, says, and STXlib's allocator is reached through the boundary's `memory.hpp` |

## Outside the three libraries

The Windows own runtime's libraries (STXlib's C library, the startup objects, the MSVC C++ runtime) are STXlib targets of their own, and libc++ 23 built static against STXlib's own headers with `_LIBCPP_NO_VCRUNTIME` is a separate build (`tools/windows_libcxx`). Their headers are in this manifest as `windows_crt`; the libraries need manifests of their own, STXlib's runtime targets and libc++'s, before a Windows image links from manifests alone.

## Points the format must settle

1. **The spelling of `place`.** The rulings name `place` with two values and say the engine stages a library's system headers "as one directory"; this draft writes it as a key of each `system_headers` entry, `{ tree = "...", place = "first" }`. If the amended text makes `place` a key of the library, the lines change and nothing else does.
2. **A library of headers only** (`c_overrides`, `windows_crt`) must not be `empty-target`: the amended 3.13 counts its `system_headers` and `internal_headers`.
3. **Internal headers staged at their package paths**, so that a relative include from a source or from another internal header resolves (see "How the manifest is laid out"). Without it, `flush.cpp`'s `"variant_functions.hpp"` and every kernel text's relative include fail.

## Discrepancies found

- The brief and the study count 47 sources in `src/core/`; at the pin the boundary's list (:813-862) holds 46 under `src/core/`, plus `c_library.cpp` and the two `cxx_runtime` sources, 49 in all.
- The ManagedThread default is 64 slots at the pin (:1087), not the 8 the study records; R20's committed header holds 64, STXlib's default.
- CMake defines the math region switches, the hardening and the AUTO switches directory-wide, for STXlib's own targets only; the manifest makes the region switches public on the state (ruling 5), so they also reach MIR's compiles, where CMake's would not reach a consumer.

## Settled by the Coordinator (2026-12-24)

1. `system_headers` gains no `when`: "The Windows runtime's own C and API headers are a C library's headers, so they are a library of their own in STXlib's manifest, with `when = { os = "windows" }` on the target and `place = "c_library"`, named by `uses` from the libraries that need it; the overriding layer (`math.h` and what follows it, `place = "first"`) is another library, unconditioned. One library, one place." The manifest has `c_overrides` and `windows_crt`, used by the state.
2. "`house` is exactly what STXlib's build sets at the pinned revision, transcribed": the warning set as warnings, with thread-safety and dangling as errors. "Strict arithmetic (no contraction, no fast-math) is MIR's rule for every compile of every package and every program, under any `rules`"; the frame pointer under instrumentation follows the `instrument` slot and under Windows arm64 the target, "rows of the same policy table, keyed on those slots, not words of `house`." The table is seedbuild's (`mir/boot/MANIFEST.md` 3.3) and MIR.Driver inherits it. A difference of GUI.Forms' or stx's own set from STXlib's comes to the Coordinator when their manifests are written; `house` is not widened to a union.
3. "No schema change, and no rule in the engine that knows a feature of STXlib. Condition `surface_unsupported.cpp` on the feature alone. A request that chooses the framebuffer where it cannot compile fails in the compile, which is an honest refusal." The manifest does so.
