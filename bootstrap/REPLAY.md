# Reproduce on an isolated Apple Arm64 worker

Use an existing trusted LLVM 23.1.7 release source tree with LLVM, Clang, LLD and CMake sources. Use a matching stock static Ninja build with all original object files, archives, compiler, PCHs and the compile database. No source download is needed by this experiment. The private compiler builder reuses compiler and linker commands. Never point it at an untrusted build database.

Set `SRC` to the source root containing `llvm/`. Set `STOCK` to the original stock build root containing `bin/clang-23`, `lib/clang/23` and the static archives. Set `CORE` to stx_priroda c00b064 on its `stalls` branch, with [line-budget.patch](engine/line-budget.patch) applied to a copy. Rebuild everything if the engine changes, since its clock is inline. Use absolute paths. Use CMake, Ninja, Python 3.11 or later and matching LLVM 23 tools first on PATH. Keep the scratch and temporary directories on a volume with room for three clean LLVM/Clang trees. The Neo is for editing and coordination only.

The stock build used the release flags in [rounds.py](tools/rounds.py). It was built from the unedited source tree in a separate directory. The dependency flags request the Clang and LLD projects, AArch64 and X86 targets, static analyzer, release mode and disabled assertions, with XML, zlib, zstd, benchmarks, examples, bindings and ccache excluded. See the script for the exact command. No existing compiler is overwritten.

## Prepare private tools

Start in this directory, with a fresh scratch directory. Use a trusted original compiler from the same LLVM release to build the helpers. On the measured host the installed LLVM shared library is `libLLVM-23`.

```sh
set -eu
export PYTHONDONTWRITEBYTECODE=1
mkdir private
mkdir private/tmp
export TMPDIR="$PWD/private/tmp"
cmake -S "$CORE" -B private/engine -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build private/engine -j 1 --target stx_priroda_stalls
lib="$(llvm-config --libdir)"
clang++ -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Wshadow -Wconversion -pedantic -fno-rtti \
  -isystem "$(llvm-config --includedir)" llvm/network.cpp llvm/collect.cpp \
  -L"$lib" "-Wl,-rpath,$lib" -lLLVM-23 -o private/indexer
python3 -B tools/compiler.py "$STOCK" "$PWD/../scheduler" "$CORE" private/engine private/shaper
```

The builder derives temporary versions of three compiler files in its own workspace. The optimization-pipeline hook runs after the ordinary IR optimizations. The pre-allocation hook connects block demand to the live ready queue. The hook in LLVM's machine sinking pass keeps it away from blocks that received raised work. These temporary versions are used to construct the private round-two driver only. All three rounds use the same unmodified input source tree.

## Timed work

Run these serially. Use the same process priority for all three builds. The individual run records include configure and Ninja times. The collector time is charged to the optimizing round. The comparison script processes completed products only.

```sh
nice -n 5 python3 -B tools/rounds.py 1 "$SRC" "$STOCK" private
nice -n 5 python3 -B tools/index.py private/indexer private
nice -n 5 python3 -B tools/rounds.py 2 "$SRC" "$STOCK" private --candidate private/shaper/clang-23
nice -n 5 python3 -B tools/rounds.py 3 "$SRC" "$STOCK" private
python3 -B tools/products.py private private/results
```

The first two output trees remain separate. Round three accepts only the saved round-two product as the driver. A failed round cannot be resumed as a clean timing. Preserve its log and restart that round from an empty tree. If any input or measurement setting changes, treat it as a different experiment.

Inspect `private/results` and the private difference lists. `first-last-differences.json` contains the exact relative output names that differ. `first-middle-differences.json` describes which outputs the intervention changed. The decisive comparison is the first against the last. Do not infer any speedup from the number of changed objects.

## Restarting the interrupted pair

The measurements in this directory followed an interruption. On the worker the completed first and second builds were preserved, and the interrupted third build's stop record and partial tree were still present. In that specific state, the following driver archives the partial tree and runs only the requested pair. A fresh checkout can instead use the normal three-round sequence above.

```sh
python3 -B tools/replay_pair.py "$SRC" "$STOCK" private
python3 -B tools/products.py private private/results
python3 -B tools/ledger.py private private/targets.csv
python3 -B tools/verify.py private/results --ledger private/targets.csv
python3 -B tools/timeline.py private/results private/targets.csv private/timeline.html
```

Round three runs first, using the compiler built in the existing round two. The driver then preserves the earlier stock run in `private/previous-pair` and runs a fresh stock build. If it finds an unrelated compiler before the second launch it stops. Use `--stock-only` after the worker clears in that case. No historical stock timing is substituted for the new control. The timestamps in the build records use UTC. Process samples use the M4's local offset.

## Focused checks

[tests/run.py](tests/run.py) builds and runs all of them. [tests/network.cpp](tests/network.cpp) exercises depth, cycles, repeated edges, saturating arithmetic, an exact-name collision check and malformed offsets. [tests/gate.cpp](tests/gate.cpp) draws random graphs and checks the gate's rules, legality, exact ties, independence from edge order and the price of the committed route. [tests/ir.cpp](tests/ir.cpp) reads [a control module](tests/kernel.ll), runs the IR levels and verifies the result. The runner does this twice and compares the bytes, checks that the counters partition and that no committed cost exceeds the incoming cost, then links the changed module with [reference answers](tests/check.cpp) for overlapping and disjoint inputs, recursion and atomic/volatile ordering.

```sh
python3 -B tests/run.py "$CORE" private/checks --include "$(llvm-config --includedir)" --link /path/to/libLLVM.so
```

The runner also generates 400 straight-line functions with [memory.py](tests/memory.py), schedules them, checks that each is a permutation of the original with every volatile, atomic, fence and call in its original sequence, and runs both versions on 1,280,000 inputs: every overlap from 0 to 15 bytes for pointers without a promise, and disjoint memory for functions that promise it.

[paths.py](tests/paths.py) generates 500 functions with branches, early returns, and loads and divisions that are only valid behind their own test. The runner checks that nothing was copied or lost and that no raised operation kept a promise that is undefined to break, then runs both versions with null pointers and zero divisors, after the IR levels alone and again after the machine stage.

Add `--sanitize` in another fresh directory for ASan and UBSan with leak detection, and `--resources` when the sanitizer runtimes are not in the compiler's own resource directory. Repeat `--include` where the C headers live apart from the C++ ones.

Use a fresh scratch prefix for test runs on different hosts. Keep raw indexes, compiler binaries, traces, paths and upstream sources private. The published results use only aggregate counters, the tool versions, relative product names and digests.
