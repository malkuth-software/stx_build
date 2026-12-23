# stx_analysis

The [complete Clang self-build](bootstrap/README.md) compares stock Clang with a compiler built using all three scheduling levels. The fresh pair produced identical Ninja outputs. The reshaped compiler took 1.53% longer in that single comparison.

The [live scheduler experiment](scheduler/README.md) puts Priroda in charge of the next instruction in LLVM's ready queue. It covers Arm64 and x86-64, with separate measurements for the cost of the compiler pass and performance of the program it generates.

Find where a C++ program waits and check which source changes might help. Inspect optimized LLVM IR, reconstruct one recorded invocation, compare alternative costs at the same call boundary and see which delays reach the caller. Use the tool on demand in an isolated build.

[Recursive analysis](docs/recursive.md) · [Fence costs](docs/fences.md) · [Compiler measurements](docs/clang-results.md) · [Instruction viewer](docs/explorer.md) · [First Clang study](docs/clang.md) · [Pricing commands](docs/dna.md) · [Model and limits](docs/model.md) · [Design](DESIGN.md) · [Contributor rules](AGENTS.md)

## From a repeated block to a Clang refactor

On eight observed compilation jobs, 203,862 lookups of included source locations took 288,098,863 additional linear steps. Changing only the starting bucket policy of that table brought the count to 482,126. A second change avoids repeated diagnostic tree lookups.

The [two changes together](docs/clang-results.md) cut retired instructions by 3.42% and wall time by 1.60% at the paired median on 16 fresh macOS Arm64 jobs. The program built with each compiler was byte-identical in the separate Priroda test. The [reproduction guide](docs/clang-reproduction.md) covers the isolated compiler builds, cases and raw pair summaries.

With a retained scan and matching block profiles, use the new command on a worker.

```sh
stx-analysis recursive scan profiles out/recursive --arch arm64
```

Read `out/recursive/nested.json` to find repeated work, local changes, proposed call neighbors and costs inherited from children. Read [how to make the profiles and interpret the numbers](docs/recursive.md) before acting on a suggestion.

## One finding

In Clang's `ASTWriter.cpp`, `AddSourceRange` calls `AddSourceLocation` twice. Consider one explicit path where both raw locations are zero and the output vector has room. On this path, making either of two loads from `SmallVector.h` line 83 cheaper by seven model units gives two different answers. The first saves zero. The second saves fourteen in the caller. The distinction is the other work in flight and the next consumer. [Reproduce the seven comparisons](docs/clang.md).

## Where the price comes from

The inspector owns IR extraction, path and source mapping, workload inspection and presentation. [stx_priroda](https://github.com/malkuth-software/stx_priroda) owns the separate C++ cost engine. Its input is the order that already exists. The optional `dna` commands ask how much a specified edit costs. A quote leaves the source and binary alone.

For the standard inspector, build this repository only. For `explore`, `dna` and `recursive`, install both projects under the same prefix or place `stx-extract`, `stx-flow`, `stx-count`, `stx-hierarchy` and `stx-priroda` on PATH. On a build worker with a matching LLVM installation, start with the following commands.

```sh
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 2
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/out"
export PATH="$PWD/out/bin:$PATH"
stx-analysis --help
stx-analysis explore tests/flow.ll selection --caller parent --path 0,2,3 --out out/selection.html
stx-analysis dna encode tests/flow.ll out/example --arch arm64
stx-analysis dna find out/example caller
```

Open `out/selection.html` to inspect the full graph, select an alternate branch and play the ticker. Use the returned body ID to inspect the call at site 1. [The command guide](docs/dna.md) also covers whole functions with branches, repeated blocks, saved versions and price queries kept in memory. For a checked build, use a separate directory with `-DSTX_SANITIZE=ON`. Verify both tools together with `python3 -B tests/bridge.py build/stx-flow "$(command -v stx-priroda)"`.

## Check a source refactor

Use a designated build worker with CMake 3.20+, Ninja, Python 3.11+, and matching Clang, LLVM development headers, shared LLVM library, llvm-config, llc and llvm-objdump on PATH. Linux x86-64 and macOS arm64 are the two study platforms. Build the pure C++ workload alone with `-DSTX_LLVM=OFF`. The LLVM frontend reads IR produced by a compatible toolchain. A recent clang++ alone does not supply the LLVM development library.

```sh
sh tools/toy.sh build demo
python3 -B bench/walk.py demo walk-results
```

Eight cursors follow one immutable permutation. Each lane accumulates 32-bit payloads modulo 2³². Compare one stream at a time, two groups of four and all eight together. The oracle walks the permutation that generated the cells and checks every cursor and sum. Each timed round excludes setup, checking, tracing and reporting. The order cycles through all six permutations after warm-up. Use fresh output directories.

The x86-64 run on an i7-1165G7 with LLVM 21.1.8 found the following [measurements](evidence/walk-x86/summary.json). Each row contains 54 rounds across three seeds. The ratio is the median of the paired ratios.

| Cells | Steps per lane | Serial median | Four at once | Eight at once | Serial / eight |
|---:|---:|---:|---:|---:|---:|
| 4,096 | 16,384 | 169 µs | 46 µs | 41 µs | 4.13× |
| 65,536 | 8,192 | 566 µs | 156 µs | 101 µs | 5.62× |
| 1,048,576 | 65,536 | 7.64 ms | 2.10 ms | 1.24 ms | 6.19× |
| 4,194,304 | 131,072 | 59.8 ms | 18.1 ms | 11.0 ms | 5.39× |

At 512 observed IR events per window, median span fell from 682 to 172 to 82 model units. The register allocator created zero, two and eight spill slots respectively. A shorter chain and a larger live set can both be real. The measured result decides which matters on a particular workload. This experiment is intentionally rich in independent work. It does not predict a compiler or application speedup.

[M4 data](evidence/m4/walk-arm/summary.json) is kept separately. Compare the original and changed orders offline.

```sh
stx-analysis analyze demo/serial.jsonl --trace demo/serial.events --window 512 --stride 128 --top 3 --json
stx-analysis geometry demo/striped.graph/region-0001.json --partition 32
stx-analysis context demo/striped.graph/region-0001.json --begin 10 --end 30
stx-analysis view demo/serial.graph/region-0001.json \
  demo/quartets.graph/region-0001.json demo/striped.graph/region-0001.json \
  demo/predicate.graph/region-0001.json --label serial --label quartets \
  --label striped --label predicate --walk-summary walk-results/summary.json --out out/walk.html
```

## Use a real project

Start with a **trusted** CMake compilation database in an isolated, fully configured build. Check its generated headers and compiler flags first. The replay executes compiler commands and can load code. This is not a sandbox. Try a small selection before a full scan.

```sh
python3 -B tools/scan_build.py /path/to/compile_commands.json scan \
  --compiler "$(command -v clang++)" --extract build/stx-extract \
  --match 'component/.*\.cpp$' --jobs 2 --trace --keep
python3 -B tools/corpus.py scan corpus
python3 -B tools/phases.py scan > out-phases.json
python3 -B tools/headers.py /path/to/compile_commands.json scan > out-headers.json
python3 -B tools/repetition.py scan --depth 2 --top 30 > out-repetition.json
```

`corpus/summary.json` ranks distinct per-unit functions by dependence span, serial loads, predicate depth, predicate readiness and result lifetimes. `units.jsonl` links each translation unit to its facts. Re-run `tools/analyze.py` on an individual facts file with `--function REGEX` to investigate a region. Static ranking has no execution frequency. Check the path with representative inputs before editing it.

The scan emits optimized IR and line tables. It strips selected instrumentation and precompiled-header arguments. It omits machine code emission and linking. Capture the normal build separately. Keep sources, absolute paths, bitcode, address events, maps and unreviewed time traces private.

## Where to look

- `src/extract.cpp` and `src/record.cpp` expose static and dynamic observations.
- `src/flow.cpp` preserves SSA identities, path visits and direct-call bindings for the cost engine.
- `src/count.cpp`, `tools/recursive.py` and `tools/stx/rollup.py` connect measured blocks to the hierarchy and reconcile the work across recursive components.
- `tools/stx/` handles memory order, region composition, surrounding context and repeated work.
- `tools/explore.py` links a full branch graph to priced paths, individual instruction timing, data flow and SVG export.
- `tools/dna.py` coordinates the two installed programs and writes self-contained offline reports.
- `bench/` holds reproducible worker experiments. `tests/` covers the inspector, interface and sources of false positives.
