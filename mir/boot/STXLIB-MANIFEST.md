# STXlib's manifest: what each construct of its CMake build becomes

Status: draft, 2026-12-24, for MIR.Boot's integrator and the Coordinator. It accompanies `mir.toml` at the root of STXlib's tree, branch `mir/manifest` (commit `3184a042`, over the pin `0b2c5d50`), which describes `stxlib_state`, `stxlib_boundary` and the part of `stxlib_algorithms` MIR stands on as the libraries `state`, `boundary` and `algorithms` of the package `stxlib`, in format 1 of `planning/MANIFEST.md` with the Coordinator's rulings of 2026-12-24 (FOUNDATION.md rulings 26 to 29). Line numbers are those of STXlib's `CMakeLists.txt` at `0b2c5d50`. No reader reads the manifest yet; it was checked against the specification by reading, line by line.

## Inputs

- The owner, relayed by the Coordinator: "stxlib's designed to run inside a membrane. we also run inside that membrane. this allows us to override lots of things very intelligently, and to transparently and intelligently insert upgrades later over functions in our own libc."
- `planning/FOUNDATION.md` (rulings 17, 26 to 29); `planning/MANIFEST.md` (format 1); `studies/mir-on-stxlib.md` sections 5.2 and 6; `planning/briefs/boot.md` 3.3 and 3.4.2; STXlib's `AGENTS.md` and `CMakeLists.txt` at the pin.
- The Coordinator's rulings 1 to 5 on format 1 for this piece, and MIR.Core's integrator's statement of R20: `src/core/managed_thread_shape.hpp` holds plain `inline constexpr` values 64 and 256, with no macros, and is included as `"core/managed_thread_shape.hpp"`; the kernels compiled twice become one small source per kernel and variant over a shared private include, names not yet fixed.
- The header lists were computed by following every `#include "..."` from the listed sources and from the header-only headers MIR needs (`heap`, `search`, `inline_vector`, `ascii`, `std_allocator`, `unique`, `shared`, `unique_callback`), resolved as the compiler resolves a quoted include: the includer's directory, then `include/`, then `src/`. Every include of every branch of a conditional was followed, so the lists may hold a header that one target never reads; none is missing that a listed source names.

## How the manifest is laid out

**The public headers** are split among the three libraries by one rule: each header is declared once, on the lowest library whose sources reach it. A header no source of the three reaches, but which MIR needs, goes to the lowest library that covers every header it includes. Every header's own includes then lie in its library or below, so the lower triangle holds: `algorithms` uses `boundary`, which uses `state`. The state declares 21 headers (`types`, `view`, `text_view`, `result`, `error`, `fail_fast`, `require`, `casts`, `callback`, `gate`, `inline_vector`, `ascii` and the shadow and tracing headers); the boundary 51 (memory, containers, files, threads, processes, io, the vocabulary and the header-only `heap`, `search`, `std_allocator`, `unique`, `shared`, `unique_callback`); the algorithms 12 (`calendar`, `crc32c`, `frozen_map`, `hash`, `hash_map`, `json`, `json_tape`, `math`, `numeric_text`, `ordered_map`, `random`, `simd`). No public header includes a header under `src/`.

**The internal headers** are the headers under `src/` that the sources include by their path below `src/`: 17 on the state, 48 on the boundary (with `src/core/managed_thread_shape.hpp`, `# R20`), 34 on the algorithms. The 18 headers of `src/algorithms/math/` and `src/algorithms/json/` that sources include by a name relative to their own directory (`"variant.hpp"`, `"pow5_table.inc"`) are private includes in the algorithms' `sources`, beside the sources that include them, because only those sources include them and only by the relative name.

**The membrane's layer** is the state's `system_headers = [{ tree = "src/hosted/c_library/include", place = "first" }]`: a tree, so that an override the owner adds to that directory joins without an edit of the manifest.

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
| Display surface: the Linux framebuffer pair, else `surface_unsupported.cpp` | :1036-1065 | boundary `sources`: the pair `when = { os = "linux", features = { surface = "framebuffer" } }`; `surface_unsupported.cpp` `when = { features = { surface = "unsupported" } }` (see "Inexpressible", 1) |
| The algorithm subset of section 5.2 | :1397-1501 | algorithms `sources`, in CMake's order |
| Math kernels twice on x86-64 (v128 into the library, avx2_fma as an object set appended to it), once on AArch64 (native) | :1309-1328, :1347-1351, :1548-1567 | algorithms `sources`: 13 shared kernel texts as private includes, then 13 v128 selectors `when arch x86_64`, 13 native selectors `when arch aarch64`, `constants.cpp`, `dispatch.cpp`, `flush.cpp`, and the 13 avx2_fma selectors last, where CMake's object set lands in the archive. Every name `# R20 names pending` |

### Include directories and definitions (study 6.2, and more found in `CMakeLists.txt`)

| Construct | CMake | Manifest |
|---|---|---|
| Public `include/` | :730-733, :1125-1128, :1528-1531 | each library's exhaustive `headers` |
| Private `src/` | :734-735, :1129-1130, :1532-1533 | `internal_headers` on each library, and private includes in the algorithms' `sources` |
| The generated directory, boundary only | :1104, :1131 | gone: R20 commits `src/core/managed_thread_shape.hpp`, an internal header of the boundary |
| `src/hosted/c_library/include` SYSTEM BEFORE, PUBLIC on the state | :736-742 | state `system_headers`, `place = "first"` |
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
| `STXLIB_MATH_VARIANT`, `STXLIB_MATH_DISPATCH_X86`, `STXLIB_MATH_AVX2_FMA` | :1548-1566 | `STXLIB_MATH_DISPATCH_X86=1`, which only `dispatch.cpp` reads, as an algorithms `define` `when arch x86_64`; the variant in each R20 selector's own text (see "R20") |
| `_GNU_SOURCE` (Haiku), `__USE_MINGW_ANSI_STDIO=0` (MinGW), `_LIBCPP_DEBUG_RANDOMIZE_UNSPECIFIED_STABILITY` (test builds) | :76-78, :338-340, :353-376 | outside: none of those hosts or builds is MIR's |
| `STXLIB_STATE_PRIVATE`, the fixed-region definitions, `STXLIB_XML_BOUNDED_ONLY`, `STXLIB_FFT_CHECKED_LANES` | :483-491, :542-569, :1394-1395, :1522-1527 | outside: options off in MIR's configuration, or libraries outside the subset |

### Flags (study 6.3)

No compile word appears in the manifest. Every row below is engine policy, set by `rules = "house"`, `exceptions = false` and the language of each source's extension.

| Construct | CMake | Manifest |
|---|---|---|
| `-std=c++20` | :10-12 | the `.cpp` extension |
| `-ffp-contract=off -fno-fast-math -fno-math-errno` | :300-310 | `rules = "house"` ("no error-number setting by mathematical functions"); the contraction and fast-math pair is format 1's float discipline (MANIFEST.md 5) |
| `-fstack-protector-strong` | :311-323 | `rules = "house"` |
| `-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wthread-safety -Werror=thread-safety -Werror=dangling` | :274-299 | `rules = "house"` ("the warning set as errors"). CMake makes only the thread-safety and dangling warnings errors; the house rules make the whole set errors, which is stricter |
| `-fno-exceptions` on every source; the recorder's two sources `-fexceptions` only with `STXLIB_EXCEPTIONS=ON` | :265-272, :391-394, :1149-1150 | `exceptions = false`; `exception_shadow.cpp` and `optional_copy.cpp` are ordinary boundary sources |
| Hidden visibility and inlines, position-independent code | :782-785, :1167-1170, :1536-1539 | `rules = "house"` |
| `-fno-omit-frame-pointer` on Windows arm64 | :397-419 | `rules = "house"` ("the frame pointer where the target needs it") |
| `-fno-omit-frame-pointer` in shadow builds | :1139-1145, :1535 | engine policy under `instrument`, which the house rules must state (see "Inexpressible", 4) |
| `-funwind-tables` or `-fasynchronous-unwind-tables` | :759-768 | outside: own exception runtime only |
| `-fno-semantic-interposition` | :791-810 | outside: a shared state only |
| `-mllvm -disable-postra-machine-sink` where the LLVM 23 package is unpatched | :96-109 | outside: the seed is the gf2 package, which carries the fix (:98) |
| `-fstx-trace`, `-mgeneral-regs-only`, `-fno-stx-trace`, `-Wno-unused-command-line-argument` on `.S` | :660-698, :1154-1164 | outside: tracing and the own exception runtime are off |
| Integer checks | :84-94 | outside |

### Libraries linked (study 6.4)

| Construct | CMake | Manifest |
|---|---|---|
| Threads on Linux | :756, :786-789, :1171 | state `link`, `{ system = "pthread", when = { os = "linux" } }` |
| `CMAKE_DL_LIBS` on glibc | :1198-1202 | boundary `link`, `{ system = "dl", when = { os = "linux", features = { c_library = "glibc" } } }` |
| `-l:libgcc_s.so.1` ahead of libc++, libc++ on glibc without the own exception runtime | :1203-1232 | boundary `link_words`, the same linker words `when = { os = "linux", features = { c_library = "glibc" } }`: MIR always links libc++, so the probe's answer is fixed |
| `-z,nodelete` | :777-781 | outside: a shared state only |
| libSystem on macOS | implicit | state `link`, `{ system = "System", when = { os = "macos" } }`. Boot's brief pins a text stub of libSystem in the seed (3.2); how the engine binds `system = "System"` to it is the engine's |
| Windows: `bcrypt shell32 ole32 kernel32 mincore synchronization ws2_32 advapi32`, kernel32 before mincore | :1178-1197 | boundary `link`, `.def` entries from `src/hosted/windows/api/lib/` in that order, kernel32 from `lib/arm64/` on AArch64 |
| The own-runtime target: STXlib's C library, startup and C++ runtime, libc++ 23 static against STXlib's own headers, the include order, `-nostdinc`, `-nostdlib /NODEFAULTLIB` | `cmake/windows-msvc-own.cmake` | not in this manifest (see "Inexpressible", 2) |

### Configure-time generation and probes (study 6.5)

| Construct | CMake | Manifest |
|---|---|---|
| `stxlib_generated/managed_thread_shape.hpp` (`build_slot_count`, `build_slot_mib`) | :1072-1119 | R20: the committed `src/core/managed_thread_shape.hpp`, internal header of the boundary, values 64 and 256, STXlib's defaults. FOUNDATION.md ruling 17 called for a generate step; R20 replaces it with a committed file, so the manifest has no step |
| glibc against musl | :49-60 | feature `c_library`, default `glibc` |
| libc++ for the test randomizer | :353-367 | outside (test builds) |
| Windows arm64 | :410-419 | the target's `arch`, through the house rules' frame pointer |
| `-fstx-trace` | :671-672 | outside (tracing off) |
| `-fno-semantic-interposition` | :800-801 | outside (shared state) |
| The Linux framebuffer headers | :1049-1062 | feature `surface`, default `unsupported` |
| libc++ on glibc | :1216-1222 | fixed: MIR links libc++ |
| The `gf` banner | :103-109 | outside: the seed is gf2 |
| The allocator default (host under sanitizers) | :510-516 | no feature: `stx_minmallocpp` under `instrument` none or profile, the host backend under address_undefined or thread |
| Every other generated file (tables `.inc`, `detail/ic/*.hpp`, `*_ic_checks.hpp`) | committed | ordinary headers and private includes; `src/zones/zone_data.inc`, `pow5_table.inc` and the `_ic_checks.hpp` files appear in the lists |

## What depends on R20

1. `src/core/managed_thread_shape.hpp`, committed, plain `inline constexpr` values, included by `managed_thread.cpp` as `"core/managed_thread_shape.hpp"`; listed among the boundary's internal headers, `# R20`. Its values are STXlib's defaults for native targets, 64 slots of 256 MiB (:1086-1088), which MIR follows.
2. The math kernels: 13 shared kernel texts as private includes and 39 selectors (13 native, 26 x86-64), each setting its variant in its own text. Every name is a placeholder of the form `<kernel>.inc`, `<kernel>_v128.cpp`, `<kernel>_avx2_fma.cpp`, `<kernel>_native.cpp`, marked `# R20 names pending`.
3. **`constants.cpp` and `dispatch.cpp` also read `STXLIB_MATH_VARIANT`** (both, through `variant.hpp`, which stops the compile without it: `src/algorithms/math/variant.hpp:27-29`). CMake gives them `v128` on x86-64 and `native` on AArch64 target-wide (:1549, :1566). With the variant set in each selector's text, a target-wide definition would collide with the avx2_fma selectors' own. These two files go into R20, which makes them select their variant in their own text as the selectors do; the manifest defines no `STXLIB_MATH_VARIANT` and needs no change when R20 lands, beyond the selectors' names.

## How a MIR program takes the layer (FOUNDATION.md ruling 29)

In the `mir-program` kind the qualifier `stxlib` is admitted in `uses` and names a library of STXlib's package, for example `uses = ["stxlib.algorithms"]`. The builder resolves it from STXlib's own manifest, and its program table gains STXlib as row 0, the parent every program may name. A MIR module's closure then holds STXlib's libraries: their public headers, their `system_headers`, their `public_defines` and their link entries reach every MIR compile and image whose closure holds them, so every MIR program takes the membrane's layer, STXlib's `math.h` first, through its dependence on STXlib and through nothing else. `internal_headers`, `rules` and `exceptions` stay STXlib's. STXlib's commit is pinned in stx_build's `mir-lock.json` as the repository entry `stxlib`, which MIR.Core's integrator moves.

The library a MIR module uses follows the lower triangle (algorithms uses boundary uses state):

| A MIR module that needs | `uses` |
|---|---|
| any container or index (`hash_map`, `ordered_map`, `frozen_map`), JSON, hashing, numeric text, the SIMD level, randomness or STXlib's mathematical kernels: in practice every program, MIR.Core's `number`, `test` and `finding` and every program from MIR.Base up | `"stxlib.algorithms"` |
| only the vocabulary, results and errors, the allocator, vectors and buffers, text, paths and files, threads, waits, child processes, clocks and the environment: for example MIR.Core's `cli` | `"stxlib.boundary"` |
| nothing beyond the state's headers | no MIR module: `include/stxlib/gate.hpp` is the state's but means what `STXLIB_NO_EXCEPTION_RECORDER`, a boundary definition, says, and STXlib's allocator is reached through the boundary's `memory.hpp` |

## Inexpressible, or expressed only approximately, with the amended keys

1. **One path under a union of conditions.** `surface_unsupported.cpp` belongs to macOS, Windows, and Linux without the framebuffer: a union across slots, which format 1 writes as two entries, and two entries of one path are `duplicate-path` (MANIFEST.md 3.14, P1 step 4). The manifest conditions it on the feature `surface` alone, which equals CMake on every system as long as `framebuffer` is chosen on Linux only. Choosing `framebuffer` for macOS or Windows leaves no surface source and fails to link, where CMake would ignore the request. Exact expression would need `duplicate-path` to admit one path under disjoint conditions, or the feature to be restricted to an `os`. No key is proposed here.
2. **The Windows own-runtime target.** Its CRT and API headers (`src/hosted/windows/crt/include`, `src/hosted/windows/api/include`) are a C library's own headers, the next use of `place = "c_library"`, but they belong to Windows only, and ruling 1 makes `system_headers` entries unconditioned. Its libraries (STXlib's C library, the startup, the MSVC runtime) are STXlib targets outside the three, and libc++ built static against STXlib's own headers is a separate build (`tools/windows_libcxx`). The manifest therefore carries the Windows sources, the definition and the `.def` import libraries of the three libraries, and not the own-runtime layer. Expressing that layer needs a condition on `system_headers` (or a separate library per system) and manifests for STXlib's runtime targets and for libc++.
3. **`STXLIB_MATH_VARIANT` for `constants.cpp` and `dispatch.cpp`.** See "What depends on R20", 3. Format 1 has no per-source definition, so this is R20's to settle in STXlib's sources.
4. **Flags that are engine policy and must be stated as such.** `rules = "house"` is described as the warning set as errors, no `errno` from mathematical functions, the strong stack protector, hidden visibility and inlines, position-independent code and the frame pointer where the target needs it. STXlib's build also needs, and the house rules must state: `-ffp-contract=off -fno-fast-math` (format 1's float discipline), STXlib's exact warning set (`-Wpedantic -Wconversion -Wshadow -Wthread-safety` beyond `-Wall -Wextra`, with `-Werror=dangling`), and `-fno-omit-frame-pointer` whenever `STXLIB_SHADOW` is on, which in MIR's configuration means under `instrument`. If the house rules do not include them, no manifest key can, because no compile word may appear in a manifest.
5. **The spelling of `place`.** The rulings name `place` with two values and say the engine stages the entries "as one directory"; this draft writes it as a key of each `system_headers` entry, `{ tree = "...", place = "first" }`. If the amended text makes `place` a key of the library, the line changes and nothing else does.
6. **Relative includes of internal headers.** Every header under `src/` that a source includes by its path below `src/` is an internal header; the 18 headers included only by a name relative to the includer's directory are private includes beside their sources, which the block view of `mir/boot/MANIFEST.md` 3.2 serves. A header included both ways would need both, which `duplicate-path` refuses; none is, at the pin.

## Discrepancies found

- The brief and the study count 47 sources in `src/core/`; at the pin the boundary's list (:813-862) holds 46 under `src/core/`, plus `c_library.cpp` and the two `cxx_runtime` sources, 49 in all.
- The ManagedThread default is 64 slots at the pin (:1087), not the 8 the study records; R20's committed header holds 64, STXlib's default.
- CMake defines the math region switches, the hardening and the AUTO switches directory-wide, for STXlib's own targets only; the manifest makes the region switches public on the state (ruling 5), so they also reach MIR's compiles, where CMake's would not reach a consumer.

## With the Coordinator

These are decided by the Coordinator, not by this manifest, and the draft stands on them as they are:

1. **`when` on `system_headers`**, for the Windows CRT and API layer (`src/hosted/windows/crt/include`, `src/hosted/windows/api/include`, `place = "c_library"`), so that the own-runtime target's headers can be declared on Windows alone ("Inexpressible", 2).
2. **The exact content of `rules = "house"`**: `-ffp-contract=off -fno-fast-math`; the warning set (`-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wthread-safety`) and which of those warnings are errors (CMake makes only `thread-safety` and `dangling` errors, the house text says "the warning set as errors"); and `-fno-omit-frame-pointer` in sanitizer builds, where `STXLIB_SHADOW` is on ("Inexpressible", 4).
3. **`surface_unsupported.cpp` conditioned on the feature `surface` alone**, relying on `framebuffer` being chosen only on Linux ("Inexpressible", 1).

`constants.cpp` and `dispatch.cpp` and their variant go into R20 ("What depends on R20", 3); nothing here waits for that.
