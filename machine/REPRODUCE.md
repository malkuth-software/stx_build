# Reproducing the live LLVM study

Use an isolated build worker. The Neo workstation is reserved for editing and coordination. Private outputs can include source paths, compiler commands, symbols and machine traces. Keep them outside the published tree. The full experiment runs one compilation at a time. Use the low-priority process setting appropriate to the worker and keep several GiB free for linking and traces. A pre-existing Clang build is a prerequisite for the live experiment.

## Portable checks

Start in the `machine` directory. Use CMake 3.20 or later, Ninja, C++20, Python 3.11 or later, and a clean [stx_priroda 5070592](https://github.com/malkuth-software/stx_priroda/tree/5070592b44986cd02ca5d4211f933f0daaf7687e) checkout. Set `PRIRODA` to its absolute directory. The optional Python check exercises an independent clock, collisions between geometric and operand identities, weak edges and refusal on a mixed-latency counterexample.

```sh
export PYTHONDONTWRITEBYTECODE=1
mkdir -p private
for profile in normal checked
do
  sanitize=OFF
  if test "$profile" = checked
  then
    sanitize=ON
  fi
  prefix="$PWD/private/engine-$profile"
  cmake -G Ninja -S "$PRIRODA" -B "private/priroda-$profile" \
    -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSTX_SANITIZE="$sanitize"
  cmake --build "private/priroda-$profile" -j 1
  cmake --install "private/priroda-$profile" --prefix "$prefix"
  cmake -G Ninja -S . -B "private/$profile" -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_PREFIX_PATH="$prefix" -DCMAKE_BUILD_TYPE=Release -DSTX_SANITIZE="$sanitize"
  cmake --build "private/$profile" -j 1
  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    ctest --test-dir "private/$profile" --output-on-failure
done
```

The recorded workers ran Clang 23.1.7 on macOS Arm64 and 21.1.8 on Linux x86-64. The project suite also ran independently from a clean copy of the existing inspector, including the LLVM frontend. Use the installed runtime resource directory when the host packages its sanitizer runtimes separately.

## Build the probe

Use an existing macOS Arm64 **static Ninja build of LLVM and Clang 23.1.7** with both AArch64 and X86 enabled. Set `BUILD` to the absolute build directory. It must contain a trusted `compile_commands.json`, the matching source checkout, precompiled headers if enabled, static libraries, tools and original object files. Only use a database and build tree that you control. The scripts replay trusted compiler and linker commands. Ensure the matching `llvm-ar`, `llvm-objdump`, `clang++` and `ninja` are on PATH. The code fails if the expected scheduling hook does not match. No LLVM checkout or full compiler build is downloaded.

```sh
stock="$BUILD/bin/clang-23"
probe="$PWD/private/probe/clang-23"
python3 -B tools/build_probe.py "$BUILD" private/engine-normal \
  private/normal/libstx-window.a private/probe
python3 -B tools/controls.py build "$BUILD" "$probe" private/controls
python3 -B tools/controls.py native arm64 private/controls
```

The builder overlays one compiler source file and replaces its object in a private copy of the CodeGen archive. The LLVM object keeps the original CMake language mode. The C++20 bridge links to the portable library. To exercise the bridge under ASan and UBSan, use the sanitized engine, sanitized portable archive, a new output directory and `--sanitize-adapter`. An optional `--sanitizer-resources "$(clang++ -print-resource-dir)"` supplies the matching runtimes. Repeat the controls with that probe. The rest of the upstream compiler remains its original release build.

Transfer the generated `linux-stock.o` and `linux-apply.o` only to the designated Linux x86-64 worker's own controls directory. With the same tests and tools there, run `python3 -B tools/controls.py native linux private/controls`. This is a freestanding Linux control compiled for that ABI. The x86-64 Clang translation units in the survey use the Apple ABI and are not executed as Linux binaries.

## Survey and recheck the applied order

Run the following on the Mac worker. Keep the output directories fresh. `--resume` on the preparation, collection and selection commands is for a stopped run with the original compiler, options, source and inputs intact. Rebuild from scratch when these change.

```sh
python3 -B tools/corpus.py "$BUILD" private/ir
python3 -B tools/collect.py "$stock" "$probe" private/ir private/capture
python3 -B tools/survey.py private/capture private/survey.json
python3 -B tools/reuse.py private/capture private/reuse.json
python3 -B tools/selector.py "$probe" private/ir private/capture private/shortlist
python3 -B tools/whole.py private/capture private/shortlist private/whole.json
```

The manifest fixes thirteen Clang library translation units before measurement, separately optimized for each target. Compilation reuses the reviewed CMake options, omits build-specific precompiled headers and enables line tables. Backend replay uses `-arch <arch> -O3 -c -x ir -Xclang -disable-llvm-passes` and adds `-mllvm -verify-machineinstrs` for verified captures. The observer must match the original object's digest and diagnostics. Instrumented timing spans cover the graph build including target post-processing, mask extraction, metadata, ranking, screening and actual LLVM picks. Extra diagnostics and counter serialization are excluded from those spans. The screening measurement includes its own validation work. The observer's clock can be as coarse as an individual stage.

The selector checks all matching input IDs and projections, writes a private per-input region bit string and compares both realized orders. It repeats the experiment with and without logging and requires exact agreement. Never transplant an ordinal list to a different input. This is an inspection driver. Direct compiler environment variables do not authenticate a selection or validate a changed build. More than 65,536 regions in one compiler invocation require a different transport and are declined by the driver.

| STX_MACHINE | Effect inside the private compiler |
|---|---|
| absent or off | Retain LLVM order |
| masks | Project dependencies only |
| dry | Compute advice and retain LLVM order |
| measure, detail | Retain LLVM order and report counters, with the full diagnostic in detail |
| trial, apply | Use screened ranks at the last same-end tie, respectively logged or quiet |
| defer | Wait for a tie and skip tests that cannot establish a strict nominal gain |
| statistics, memo | Use exact decision reuse on demand, respectively with table counters or quiet |
| review, selected | Apply a region mask with live calculation, respectively with full projection audit or quiet |

## Separate measurement questions

Run each timing series alone. The quiet runs require macOS `/usr/bin/time -lp` hardware counters. Each comparison aggregates counts within one round before taking a paired percentage. One warmup rotation is excluded in the two quiet series. The first eight sources are used on both targets. Each mode appears equally often in each order position. Output checking runs outside the measured command. Hardware counts here refer to the compiler process executing on the Mac.

```sh
python3 -B tools/quiet.py "$stock" "$probe" private/ir private/capture private/basic --rounds 10
python3 -B tools/quiet.py "$stock" "$probe" private/ir private/capture private/lazy \
  --selection private/shortlist --rounds 12
python3 -B tools/reload.py "$BUILD" "$probe" private/ir private/capture private/reload
python3 -B tools/check_reload.py "$BUILD" private/ir private/header-control
python3 -B tools/cost_aa.py "$stock" private/ir private/capture private/alias-cost --pairs 6
```

The two source files for the alias follow-up were chosen after inspecting the survey. A virtual filesystem overlay changes one inline method only in this experiment. An identical-header overlay must reproduce the four original bitcode files byte for byte. All code-generation runs retain LLVM's memory-dependency construction. The separate x86 query experiment explicitly enables `-mllvm -enable-aa-sched-mi=true` in the stock compiler. The statistics count compiler-annotated spill and reload sites in assembly. They do not measure dynamic traffic.

Finally, measure the program generated by the scheduler. The following rebuilds the same thirteen Arm64 objects twice, checks each against its verified counterpart and replaces only matching members in private archives. Archive names, member order and member bytes are checked. Each comparison executable contains the original LLVM backend and driver. The scheduling overlay is absent. The matching baseline goes through the same bitcode and link path as the selected version.

```sh
python3 -B tools/relink.py "$BUILD" "$probe" private/ir private/capture private/shortlist private/pair
python3 -B tools/runtime.py "$BUILD" private/pair private/runtime --pairs 8
```

This last series alternates the first compiler by workload and round. One warmup pair is excluded. Each compiler processes a syntax-only case, a precompiled header, a bitcode file and a native object. The driver verifies the same failure diagnostic, successful exits and exact output bytes against the original executable. The comparison changes a subset of Clang library objects. It cannot establish a whole-compiler speedup on arbitrary inputs.

## Scope of published evidence

The initial trace and basic quiet series preceded the optional deferred and cached modes. The final replay compared every scored projection and the deferred and cached binaries against the original capture. The selector series uses its own verified compiler identity. Reproducing with the final probe may change counts due to the cost of the additional hooks. Results depend on compiler flags, target defaults and host load.

The public evidence contains aggregate results, basenames for source review and named control cases. Keep raw telemetry, manifests, command databases, bitcode, object files, temporary LLVM sources and per-input selections private.
