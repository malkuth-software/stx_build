# C conformance programs: candidates, licences, recommendation

No suite is admitted. This file records what was found and recommends a set. The integrator admits a suite by adding its records to `pins` and running `assemble.py archive <name>`.

The repository is Apache-2.0 WITH LLVM-exception. It may carry only files whose licence permits redistribution under that licence's terms: MIT, BSD, ISC, Apache-2.0 and public domain. It may not carry GPL or LGPL files.

## Method

The candidates were researched on 2026-12-23 by a research agent working from web search and each source's own licence files. Licence files, per-directory licence files and README provenance notes were read at the commit named in each row. Nothing was downloaded, cloned or compiled. Claims read at the source are marked [V]. Claims inferred or not opened are marked [U]. An admission re-reads the licence files inside the pinned archive itself, because the archive's digest is what binds.

## Candidates

### LLVM test-suite (`llvm/llvm-test-suite`)

`main` at `3459fcc92182642b087a0c224654e4094fe8cc31` (2026-12-22). Archive: `https://github.com/llvm/llvm-test-suite/archive/3459fcc92182642b087a0c224654e4094fe8cc31.tar.gz`.

**Licence.** The top-level `LICENSE.TXT` is Apache-2.0 WITH LLVM-exception, with the legacy NCSA licence appended [V]. It marks third-party code either by a per-directory LICENSE file or by a notice in the file. Its third-party table lists several SingleSource paths [V]: `Benchmarks/Dhrystone`, `Benchmarks/Misc`, `Benchmarks/SmallPT` and `Regression/C/gcc-c-torture/execute`, plus two folders that no longer exist. Per-directory licences found under `SingleSource/` [V]:

| Path | Licence |
|---|---|
| `Regression/C/gcc-c-torture/execute` | GPL (`COPYING` and `COPYING3`). A checkout of GCC's `gcc.c-torture/execute`. **Excluded.** |
| `Benchmarks/Misc` | Mixed: "LLVM license", PSF-2.0 (`evalloop`), and Whetstone with no stated licence. **Excluded.** |
| `Benchmarks/Polybench` | Ohio State licence with an indemnification clause. **Excluded.** |
| `Benchmarks/Dhrystone` | "LLVM license", ambiguous. Excluded as a benchmark. |
| `Benchmarks/CoyoteBench` | public domain. Excluded as a benchmark. |
| `Benchmarks/SmallPT` | MIT (C++ only) |
| `UnitTests/`, `Regression/` outside gcc-c-torture | No licence file anywhere [V], so the top-level licence covers them. Per-file headers were checked only in `UnitTests/vla.c`, which has none [V]; the other files are [U]. |

**Success.** Standard output followed by an appended `exit N` line must equal `<name>.reference_output`, compared by `fpcmp`, with tolerances for floating-point tests only [V].

**Size.** About 200 portable C programs: `UnitTests/` about 90 at its root, plus `Integer/` 46, `HashRecognize/` 15, `SignlessTypes/` 6 and `Float/` 1; and `Regression/C/` about 36 at its top level [V, counted by hand ±5%]. Some groups need special handling:
- `UnitTests/Vector/`, about 500 programs, is all target-specific.
- `UnitTests/Threads/` needs pthreads.
- `UnitTests/SetjmpLongjmp/` is disabled upstream.
- `ObjC/` and `ObjC++/` are Darwin-only.

**C11 coverage.** Mostly C89/C99 code generation, integer and floating-point semantics. Only a little is C11-specific (`vla.c`).

### c-testsuite (`c-testsuite/c-testsuite`)

`master` at `5c7275656d751de0e68b2d340a95b5681858ed07` (2020-03-08, inactive). Archive: `https://github.com/c-testsuite/c-testsuite/archive/5c7275656d751de0e68b2d340a95b5681858ed07.tar.gz`.

**Licence.**
- The framework is MIT (`LICENSE`), which explicitly excludes the test cases [V].
- `tests/LICENSE` refers each case to its `.otags` file [V].
- Tests 00002–00155 come from scc (ISC) [V for 00050, 00150, 00153, 00155; the range is inferred, U].
- Tests 00156–00220 come from TinyCC's `tests2`, which is LGPL-2.1 [V for nine files across the range].
- Test 00001 is a trivial program without provenance.

**Success.** Exit status 0, and standard output plus standard error must equal `<name>.c.expected` [V].

**Size and coverage.** 220 programs in `tests/single-exec/` [V], tagged c89/c99/c11 [V], mostly C89/C99.

### scc (`git://git.simple-cc.org/scc`, `tests/cc/execute`)

At `66f99bceac13dc773446a44f22afd4bdc5f895a8` (2026-09-15) [V]. The repository is not on GitHub. Its web view (stagit) offers no archive, so admitting it directly needs an archive made from a clone at that commit.

**Licence.** ISC [V]. The test files carry no header [V].

**Success.** Exit status 0 [V for `0001`].

**Size and coverage.** About 277 numbered programs [V]. They are a superset of c-testsuite's 00002–00155. C11 coverage is weak [U].

### slimcc (`fuhsnn/slimcc`, `test/`)

`main` at `838d9fb56fe33ab18a6a2daf40bc4050acffc039` (2026-11-24). Archive: `https://github.com/fuhsnn/slimcc/archive/838d9fb56fe33ab18a6a2daf40bc4050acffc039.tar.gz`.

**Licence.** MIT, © 2019 Rui Ueyama and © 2023–2026 Hsiang-Ying Fu [V]. `test/` holds no other licence file [V]. The README's note about removed foreign code concerns compiler code, not tests [V].

**Success.** Each program is linked with `test/host/common.c`, built by the host compiler with `-pthread`, and passes when it exits 0. `ASSERT`, `SASSERT` and `EASSERT` come from `test/test.h`, which is written to compile under GCC and Clang [V]. Lines marked `//SREJ` are negative tests whose compile must fail [V]. Upstream compiles in GNU C2y mode, so Clang needs a mapping such as `-std=gnu2x` [U].

**Size.** 106 programs, plus `test/abi/{c89,c11,c23}.c` and `test/host/` [V].

**C11 coverage, by file name** [V for `atomic.c` and `tls.c`; the rest by name, U]:

| Feature | Files |
|---|---|
| `_Atomic` with `<stdatomic.h>` | `atomic.c`, `atomic2.c` |
| `_Thread_local` | `tls.c`, `tls2.c` |
| `_Generic` | `generic*.c` |
| `_Static_assert` | `static_assertion.c` |
| `_Alignas` and `_Alignof` | `alignas2.c`, `alignof*.c` |
| `char16_t`, `char32_t` and u/U/u8 literals | `unicode*.c` |
| VLAs | `vla*.c` |
| anonymous structures and unions | `struct.c`, `union*.c` |
| compound literals | `complit*.c` |
| `setjmp` | `setjmp.c` |

It also covers C23 and GNU extensions (`bitint.c`, `constexpr*.c`, `nullptr.c`, `embed.c`, `typeof.c`, `asm*.c`, `attr_*.c`), which a C11 judge marks as out of scope.

### 8cc (`rui314/8cc`, `test/`)

`master` at `b480958396f159d3794f0d4883172b21438a8597` (2020-10-13). Archive: `https://github.com/rui314/8cc/archive/b480958396f159d3794f0d4883172b21438a8597.tar.gz`.

**Licence.** MIT [V, `LICENSE` and the `test/test.h` header].

**Success.** Each program is linked with `test/testmain.c`; `expect` macros check results, and the program passes when it exits 0 [V].

**Size and coverage.** 43 programs [V]. They include `generic.c`, `staticassert.c`, `noreturn.c`, `align.c` and `iso646.c` [names V].

### chibicc (`rui314/chibicc`, `test/`)

At `90d1f7f199cc55b13c7fdb5839d1409806633fdb` (2020-12-07, inactive).

**Licence.** MIT [V].

**Size, success and coverage.** 41 programs. Each prints `OK` and exits 0 [V]. They cover `_Atomic` and `_Thread_local`, both using pthreads [V].

**Verdict.** Admissible but superseded by slimcc. Its `test.h` declares `printf` and `strcmp` without `const` before including the system headers in `tls.c` [V]. That is likely a conflicting-declaration error under Clang 23 [U].

### picoc (`jpoirier/picoc`, `tests/`)

At `a97d94fa3d4d35c6b78b7de69faac7643e34de22` (2018-01-17).

**Licence.** BSD-3-Clause [V].

**Size, success and coverage.** At least 63 programs. Each passes when its standard output equals its `.expect` file [V, partial listing]. They cover C89 only. They are the original of TinyCC's `tests2` programs 00 to 6x.

### Excluded

- **GCC `gcc.c-torture/execute`**, in GCC and in LLVM's copy: GPL-3.0-or-later [V: the testsuite driver's header; LLVM's copy is marked GPL]. A repository under Apache-2.0 WITH LLVM-exception cannot carry it. It may only be run from a separate checkout, outside the corpus.
- **TinyCC `tests/` and `tests/tests2/`**: LGPL-2.1 (`COPYING`) [V]. The relicensing effort in `RELICENSING` is unfinished and does not name the tests [V].
- **c-testsuite 00156–00220**: copied from TinyCC, so LGPL-2.1.
- **Csmith output**: Csmith is BSD-2-Clause [V], but no licence for generated programs is stated anywhere [V, by search]. Generated programs, if used, are made at test time and are not carried.
- **cproc and lacc**: their hosts could not be read (502 and 404), so there are no findings.

## C11 coverage of the admissible set

The admissible suites cover:
- `_Atomic`, `_Thread_local`, `_Generic`, `_Static_assert`, `_Alignas` and `_Alignof`;
- the `u`, `U` and `u8` literals with `char16_t` and `char32_t`;
- `_Noreturn` (8cc);
- VLAs, compound literals and anonymous members;
- the C89/C99 core in depth (scc, the LLVM UnitTests, picoc).

No admissible suite found covers:
- `<threads.h>` (every threading test uses pthreads);
- `_Complex` and `<complex.h>` (GCC's `complex-*.c` are GPL);
- `quick_exit` and `at_quick_exit`;
- `aligned_alloc`;
- the `<uchar.h>` conversion functions;
- Annex K.

Those need programs written for MIR, under the repository's own licence.

The atomic, thread-local and `UnitTests/Threads` programs need POSIX threads from the sysroot's C library.

## Recommendation

Admit four suites. Each keeps its licence files and is recorded by URL, commit and digest.

1. **slimcc `test/`** (MIT), at `838d9fb5`: the C11 layer. Admit `test/` and `LICENSE`. Mark the C23, C2y and GNU-only programs out of scope for the C11 judge, and give the `//SREJ` negative tests their own expectation.
2. **scc's execute tests**, as c-testsuite's tests 00001–00155 (MIT framework, ISC tests), at `5c727565`. GitHub serves an archive of c-testsuite and not of scc. Admit `LICENSE`, `tests/LICENSE` and the 155 tests with their `.expected`, `.tags` and `.otags` files. The integrator may instead pin an archive made from scc itself at `66f99bce` (about 277 tests, ISC); that archive has no public URL, so it is made from a clone and recorded by its digest.
3. **LLVM test-suite** (Apache-2.0 WITH LLVM-exception), at `3459fcc9`. Admit:
   - `LICENSE.TXT`;
   - `SingleSource/UnitTests/` without `Vector/`, `ObjC/`, `ObjC++/` and `SetjmpLongjmp/`;
   - `SingleSource/Regression/C/` without `gcc-c-torture/`;
   - their `.reference_output` files.
4. **8cc `test/`** (MIT), at `b4809583`: `_Noreturn`, `_Static_assert` and `iso646.h`. Admit it with `LICENSE`.

Records for admission. The licence words escape spaces; each `-` is the archive's SHA-256, computed on the build host from the downloaded archive:

```text
archive conformance slimcc 838d9fb56fe33ab18a6a2daf40bc4050acffc039 MIT https://github.com/fuhsnn/slimcc/archive/838d9fb56fe33ab18a6a2daf40bc4050acffc039.tar.gz -
select slimcc LICENSE
select slimcc test/
archive conformance c-testsuite 5c7275656d751de0e68b2d340a95b5681858ed07 MIT\sAND\sISC https://github.com/c-testsuite/c-testsuite/archive/5c7275656d751de0e68b2d340a95b5681858ed07.tar.gz -
select c-testsuite LICENSE
select c-testsuite tests/LICENSE
select c-testsuite tests/single-exec/000
select c-testsuite tests/single-exec/0010
select c-testsuite tests/single-exec/0011
select c-testsuite tests/single-exec/0012
select c-testsuite tests/single-exec/0013
select c-testsuite tests/single-exec/0014
select c-testsuite tests/single-exec/00150
select c-testsuite tests/single-exec/00151
select c-testsuite tests/single-exec/00152
select c-testsuite tests/single-exec/00153
select c-testsuite tests/single-exec/00154
select c-testsuite tests/single-exec/00155
archive conformance llvm-test-suite 3459fcc92182642b087a0c224654e4094fe8cc31 Apache-2.0\sWITH\sLLVM-exception https://github.com/llvm/llvm-test-suite/archive/3459fcc92182642b087a0c224654e4094fe8cc31.tar.gz -
select llvm-test-suite LICENSE.TXT
select llvm-test-suite SingleSource/UnitTests/
select llvm-test-suite SingleSource/Regression/C/
exclude llvm-test-suite SingleSource/UnitTests/Vector/
exclude llvm-test-suite SingleSource/UnitTests/ObjC/
exclude llvm-test-suite SingleSource/UnitTests/ObjC++/
exclude llvm-test-suite SingleSource/UnitTests/SetjmpLongjmp/
exclude llvm-test-suite SingleSource/Regression/C/gcc-c-torture/
archive conformance 8cc b480958396f159d3794f0d4883172b21438a8597 MIT https://github.com/rui314/8cc/archive/b480958396f159d3794f0d4883172b21438a8597.tar.gz -
select 8cc LICENSE
select 8cc test/
```

The selections are prefixes of member paths below each archive's top folder. Before admitting a suite, list the members the selections take and read every licence file and file header among them; a header naming another licence is excluded by an `exclude` record.

Running the programs is a later kind of answer: their output and exit code (`CORPUS.md`). Each suite reports success in its own way:
- the LLVM test-suite: standard output with an appended `exit N` line, compared with `.reference_output`;
- c-testsuite: exit 0, with standard output and standard error compared with `.expected`;
- slimcc and 8cc: exit 0, after linking with the suite's helper.

The runner of that answer implements these three rules and nothing more.
