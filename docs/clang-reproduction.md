# Repeating the Clang experiment

This is an opt-in research build. Use an isolated macOS Arm64 worker with adequate scratch storage, Ninja, CMake, Python 3.11+, the Clang and LLVM 23.1.7 release source and bootstrap tools, development headers, libc++ and the platform SDK. Keep runtime and compiler outputs private. Review all source trees and command databases before execution. Never point these scripts at a live toolchain. The [results](clang-results.md) describe the scope.

## Inputs and two comparable builds

Run from this checkout. Provide absolute paths for SRC (an unpacked LLVM tree containing llvm/, clang/ and lld/), BOOT (bootstrap bin directory), LAB (a fresh writable workspace), LIBCXX (libc++ include/c++/v1) and PRIRODA (the [exact measured source](https://github.com/malkuth-software/stx_priroda/tree/fcd1d7e133e14cadcc3a5001cd1967b3d9f5a025)). Install the [current hierarchy](https://github.com/malkuth-software/stx_priroda/tree/ce3d43e2827d683129346b1d7c7c1b6c81147140) and this inspector on PATH. Ensure the versioned LLVM tools are first on PATH. Supply the same SDK, environment and bootstrap to both builds.

```sh
set -eu
B="$PWD/bench"
mkdir -p "$LAB/tmp"
export TMPDIR="$LAB/tmp"
SDK="$(xcrun --show-sdk-path)"
python3 -B "$B/clang_refactor.py" "$SRC" "$LAB/indexed" --variant indexed
sh "$B/clang_build.sh" "$SRC" "$BOOT" "$LAB/stock" 3
sh "$B/clang_build.sh" "$SRC" "$BOOT" "$LAB/indexed-build" 3 "$LAB/indexed/overlay.json"
python3 -B "$B/clang_controls.py" "$LAB/stock" "$LAB/indexed-build" "$LAB/indexed/overlay.json" "$LAB/indexed-commands.json"
cd "$LAB"
DB="$LAB/stock/compile_commands.json"
RES="$LAB/stock/lib/clang/23"
STOCK="$LAB/stock/bin/clang-23"
TRIAL="$LAB/indexed-build/bin/clang-23"
```

The generator creates a Clang virtual file system overlay and a reviewable `clang.patch` in a new directory. It checks exact edit anchors. No original source file changes. A new field alters the layout of the diagnostics engine. Rebuild every consumer against the same headers. Never substitute a library from the other build. The experiment keeps the ordinary LLVM backend, allocator, linker and standard library.

The controls compare all database entries after normalizing build roots and removing only the expected overlay option. They check compiler commands, not all environmental differences or executed targets. The two timed builds use the same Clang release and flags. The original profiling build had its own database, generated headers and resources. The measured jobs reused those exact inputs on both sides. When reproducing from scratch use one common database and resource directory as above. Different SDKs and build revisions will change counts.

## Find the opportunity from measured work

For a fresh corpus with no earlier scan, run the following on the worker. The set of matching targets depends on the CMake configuration. Inspect any archive membership mismatch. The relinker intentionally requires complete archive membership in the expected order.

```sh
stx-analysis scan "$DB" scan --compiler "$STOCK" --extract "$(command -v stx-extract)" \
  --match '/clang/(lib|tools/driver)/.*\.cpp$' --keep --jobs 2
ninja -C stock -t commands bin/clang-23 | tail -1 > link.txt
python3 -B "$B/clang_blocks.py" "$DB" scan stock link.txt observed \
  --counter "$(command -v stx-count)" --jobs 2
python3 -B "$B/clang_inputs.py" "$DB" split --resources "$RES" --sdk "$SDK" \
  --libcxx "$LIBCXX" --priroda "$PRIRODA" --instrumented "$LAB/observed/clang-23"
for arch in arm64 x86_64
do
  stx-analysis recursive scan split/profiles "results-$arch" --arch "$arch" --feedback
done
```

The instrumented build uses separate archives and the original driver link line. It adds atomic counters after the optimized IR stage, then lowers the probes with llc at O1. Counts and rankings come from this build. Timing it would measure the overhead of the probes. Supply `--resume` to the archive step only with unchanged inputs. Recreate the observation after changing source, flags, the lowering or compiler. The original study used the [first hierarchy revision](https://github.com/malkuth-software/stx_priroda/tree/fcd1d7e133e14cadcc3a5001cd1967b3d9f5a025). Its default policy remains the resident policy.

For the evaluation alone omit `--instrumented` and use the same manifest generator. The first set consists of eight selection jobs, the second of 21 reference jobs and the third of 16 further checks reserved for the indexing change. The inspection corpus includes code from the same Clang source tree. Held-out here refers to compilation jobs and workload profiles. The generator also writes a follow-up manifest reusing all four PCH jobs from the two evaluation sets. It was added after the header timing regression.

## Correctness and timing

```sh
python3 -B "$B/clang_equivalence.py" "$STOCK" "$TRIAL" "$RES" comparison.json
for build in stock indexed-build
do
  ninja -C "$build" -j2 BasicTests llvm-config FileCheck count not split-file c-index-test apinotes-test clang-diff
  python3 -B "$B/extra_tests.py" "$build" "$build-basic"
  "$build/bin/llvm-lit" -j2 -v -o "$build-lit.json" "$SRC/clang/test/Lexer" \
    "$SRC/clang/test/Preprocessor" "$SRC/clang/test/PCH" "$SRC/clang/test/Modules"
done
python3 -B "$B/clang_regression.py" stock-lit.json indexed-build-lit.json suites.json \
  --basic stock-basic/main-tests.log indexed-build-basic/main-tests.log
python3 -B "$B/compiler_pairs.py" "$STOCK" "$TRIAL" split/confirm.json confirm --rounds 8
python3 -B "$B/compiler_pairs.py" "$STOCK" "$TRIAL" split/held.json merged --rounds 8
python3 -B "$B/compiler_pairs.py" "$STOCK" "$TRIAL" split/headers.json headers --rounds 24
python3 -B "$B/clang_product.py" "$STOCK" "$TRIAL" product --linker "$(command -v clang++)" \
  --priroda "$PRIRODA" --resources "$RES" --sdk "$SDK" --libcxx "$LIBCXX"
```

The study supplied auxiliary tools such as opt and llvm-objdump from the matching installed LLVM suite with lit's `--param=name=path` when absent from the build. Build more utilities in the same tree if necessary. The compiler, its resource headers, c-index-test and the core lit tools come from their respective test builds. The stock run initially lacked c-index-test for four cases. The [result comparator](../bench/clang_regression.py) records those exact missing-command retries separately. It rejects retries for any other failure. No timing includes parallel builds, profiling or the lit run. Use an otherwise quiet worker where possible and retain every recorded round.

## Confirm the mechanism

```sh
for build in stock indexed-build
do
  for unit in Diagnostic SourceManager
  do
    dir="$build-$unit"
    python3 -B "$B/diagnostic_profile.py" "$build" split/train.json "$dir" --subject "$unit"
    stx-analysis recursive "$dir/scan" "$dir/counts" "$dir/measured" --arch arm64
  done
  python3 -B "$B/lookup_visits.py" "$build-SourceManager" "$build-probes.json"
done
python3 -B "$B/translation_prices.py" source-prices.json stock-Diagnostic indexed-build-Diagnostic \
  stock-SourceManager indexed-build-SourceManager
```

This instruments one translation unit at a time in separate throwaway binaries. The probe reader checks the exact LLVM 23.1.7 bucket-advance site and function identity. If an upgrade changes that loop or its inlining, relocalize it. A source-level visit count is independent of hardware stalls.

## Earlier variants

The first experiment put a repeated-file check in `getFile` (`combined`), then in `lookup` (`caller`). With a full combined build, the isolated variant command can rebuild just the implementation when the headers remain byte-identical. The `rolling` and `deeper` variants are negative controls for a different cache. `mixed` isolates the included-location indexing change. The chosen `indexed` version combines `caller` with `mixed` and needs the fresh full build above.

```sh
python3 -B "$B/clang_refactor.py" "$SRC" combined --variant combined
sh "$B/clang_build.sh" "$SRC" "$BOOT" "$LAB/candidate" 3 "$LAB/combined/overlay.json"
for version in caller rolling deeper
do
  python3 -B "$B/clang_refactor.py" "$SRC" "$version" --variant "$version"
  python3 -B "$B/clang_variant.py" candidate combined/overlay.json "$version/overlay.json" "$version-build"
done
python3 -B "$B/compiler_pairs.py" candidate/bin/clang-23 caller-build/clang-23 split/train.json placement --rounds 4
python3 -B "$B/compiler_pairs.py" "$STOCK" caller-build/clang-23 split/held.json held --rounds 8
```

In the public evidence directory each run's `summary.json` and `pairs.jsonl` have the run name prepended. `python3 -B bench/review_pairs.py placement held confirm merged headers` verifies pair counts, job balance, artifact lengths and aggregate arithmetic against those files.
