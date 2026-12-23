# Running the live scheduler

Use an isolated build worker with a few GiB of free scratch space. Keep Clang and all intensive work off the Neo. These commands assume a trusted macOS Arm64 Clang/LLVM 23.1.7 static Ninja build with Apple Arm64 and x86-64 targets, matching development headers, the original source tree, compile database and any PCH files intact. The builder replays compiler and linker commands from that existing build. It downloads nothing. Only the private output directory receives the new compiler. Use matching LLVM tools on PATH.

Start in this directory and point `CORE` to a clean Priroda checkout at c00b064 on its `stalls` branch. Rebuild everything if the engine changes, since its clock is inline. Set `BUILD` to the absolute path to the LLVM build. Python 3.11 or newer, CMake, Ninja and a C++20 compiler are required.

```sh
export PYTHONDONTWRITEBYTECODE=1
mkdir -p private
cmake -G Ninja -S "$CORE" -B private/core -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build private/core -j 1
ctest --test-dir private/core --output-on-failure
python3 -B tools/build.py "$BUILD" "$CORE" private/core private/ready
stock="$BUILD/bin/clang-23"
ready="$PWD/private/ready/clang-23"
python3 -B tools/controls.py build "$BUILD" "$ready" "$CORE" private/controls
python3 -B tools/controls.py native arm64 "$CORE" private/controls
```

The Linux controls are freestanding x86-64 ELF objects. On the Linux test worker, place the four `linux-{kernels,shuffle}-{stock,live}.o` files in its own `private/controls`. Run `python3 -B tools/controls.py native linux "$CORE" private/controls` from the same project. The x86-64 objects for the separate Clang study target the Apple ABI and do not run on Linux.

For sanitizer checks build Priroda with `-DSTX_SANITIZE=ON` in a fresh directory and run its entire test suite. Supply the checked build as the library directory in a second `tools/build.py` invocation with a fresh output directory and `--sanitize-adapter`. If necessary add `--sanitizer-resources "$(clang++ -print-resource-dir)"` to locate matching sanitizer runtimes. Repeat the controls on the checked adapter with `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` and `UBSAN_OPTIONS=halt_on_error=1`. Upstream LLVM archives keep their original release instrumentation.

## Using the private compiler

```sh
STX_READY=live "$ready" -resource-dir "$BUILD/lib/clang/23" -O3 -c input.cpp -o output.o
```

Only the private compiler understands this variable. Unset it for the original LLVM policy. `observe` uses that policy and records the resulting order. `audit` enables the live picker and records the resulting order. `live` uses the same picker with event logging off. The debug modes require the unmodified scheduling limits so that every region finishes. The adapter targets the pre-allocation generic strategy only. It supplies no post-allocation hook, CPU-specific tuning table, saved orders, learned whitelist or rank hints from benchmark results.

The builder uses a virtual filesystem overlay to change one LLVM source file. It replaces the object in a private copy of the CodeGen archive. It checks the expected revision-specific insertion points and archive member list. The source build and its installed tools stay unchanged. Keep build databases, paths, object files, raw compiler telemetry and private LLVM copies outside version control.

## Clang as input and as the resulting program

```sh
python3 -B tools/corpus.py "$BUILD" private/ir
python3 -B tools/compare.py "$stock" "$ready" private/ir private/compare
python3 -B tools/passes.py "$stock" "$ready" private/ir private/compare private/cost
python3 -B tools/relink.py "$BUILD" private/ir private/compare private/programs
python3 -B tools/runtime.py "$BUILD" private/programs private/runs --pairs 6
```

The corpus is fixed at thirteen Clang library sources on two targets, using the reviewed build options without the PCH and with line tables. Each backend gets the same optimized bitcode with LLVM IR optimization disabled on replay. The audit runs LLVM's machine verifier, checks every incoming unit appears exactly once in the resulting region and checks every strong predecessor relationship. These are checks on real executions, not a proof of equivalence for an arbitrary target. The observer takes its order after LLVM's physical-copy fixups. The control builds compare observed and quiet object bytes. The spill and reload counts come from annotated assembly and include folded accesses.

The final adapter disables LLVM's ordinary pressure tracking only in the active mode on supported targets when the target has not requested lane tracking. The previous development measurements retained the tables. Their aggregate results remain available for comparison. The commands here reproduce the current implementation.

The first timing series uses Clang's own pass report and the macOS process counters from `/usr/bin/time -lp`. It runs two rounds in opposite orders and checks equality with the corresponding untimed objects. An LLVM build exposing the pass report's instruction column is required. The measured program in that series is the compiler running the scheduler.

For the second series, the driver replaces matching members in private archive copies and checks their bytes and order. It links two Clang programs from the same thirteen Arm64 translation units. Every other member, including the LLVM backend, is unchanged. Neither program contains the scheduling hook. They compile the same four workloads, with one warmup and six measured pairs, alternating first position. Each output and a failing diagnostic are compared with the original compiler. Only aggregate measurements and the public controls' disassembly are published.
