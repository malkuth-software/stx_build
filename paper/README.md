# When an Early Load Matters

[Read the revised preprint](priroda.pdf) · [TeX source](priroda.tex) · [Ten-million-order challenge](artifact/shuffle/) · [Data](artifact/data/)

**Version 2 restores the original research question and the first experiment.** Sections 1–3 follow the ideas from the cost of a slow build to a reusable price for a wait. Sections 4–6 give the ten-million-order challenge, the LLVM pass that returned its input unchanged, and the specific ideas taken from manufacturing and train scheduling. Sections 7–9 isolate two loads on a different lowering and compare models with M4 measurements. Section 10 returns to the compiler.

The results answer different questions. On the ordinary Apple Arm64 build the 17-operation machine body stayed unchanged. On the expanded 19-operation graph LLVM moved the residual but left the modeled finish at 43 ticks. On the A55 lowering the scheduler moved two loads later, exposing a four-cycle opportunity in simulation. Keep the tests separate.

## Build the paper

The source has an embedded bibliography and a vector timeline drawn in TikZ. It needs no external figures or shell escape. Run from this directory on a build worker. The checked PDF used Tectonic 0.15.0.

```sh
mkdir -p build
tectonic --untrusted --outdir build priroda.tex
python3 -B artifact/verify.py
python3 -B artifact/shuffle/check.py
```

The Python checks use only Python 3.11+ and the archived evidence. They compare both toolchains, verify the physical assignments against operand identities, reconcile the issue timelines, recompute paired medians and check the original scheduler's choices. They do not compile or execute a test binary.

## Reproduce the first experiment

Follow [the original challenge protocol](artifact/shuffle/README.md). The [Arm64 pass comparison](artifact/data/shuffle/arm64/summary.json), [x86-64 comparison](artifact/data/shuffle/x86_64/summary.json) and [LLVM decision record](artifact/data/shuffle/arm64/choices.json) include the input and resulting orders, anonymous unit numbers and measured costs. The explanations below concern the later experiment.

## Reproduce the instruction-order experiment

Use the [solver revision](https://github.com/malkuth-software/stx_priroda/tree/ce3d43e2827d683129346b1d7c7c1b6c81147140) and a matching set of Clang, llvm-objdump, llvm-mc and llvm-mca on PATH. LLVM 21.1.8 on Linux x86-64 and LLVM 23.1.7 on macOS Arm64 were tested. Use fresh output directories. Set `LLVM_INCLUDE` to that release's development include directory and `LLVM_SHARED` to the absolute path of its shared LLVM library.

```sh
cmake -S .. -B build/engine -DCMAKE_BUILD_TYPE=Release
cmake --build build/engine --target stx-hierarchy -j 2
export PATH="$PWD/build/engine:$PATH"
python3 -B artifact/order.py build/orders
python3 -B artifact/diagnose.py build/diagnosis
clang++ -std=c++20 -O2 -DNDEBUG -isystem "$LLVM_INCLUDE" \
  artifact/pipeline.cpp "$LLVM_SHARED" -o build/pipeline
python3 -B artifact/paired.py "$PWD/build/pipeline" build/orders/orders.json build/pipelines.json
```

For a non-system LLVM installation add the matching library search and runtime paths. The LLVM API helper is optional. Priroda itself has no LLVM dependency. A different toolchain may change the kernel or the pass names. The diagnostic test checks the original lowering before applying the four interventions and fails closed when the shape changes.

- [The C++ kernel](artifact/kernel.cpp) uses the existing shuffleboard arithmetic, unsigned 32-bit wraparound, an odd divisor and read-only input references.
- [The order adapter](artifact/order.py) accepts a tightly checked straight-line AArch64 subset. It obtains an order from Priroda, constructs common register assignments, reassembles the variants, and checks data dependencies and encodings before exposing them to the CPU models. It is an experiment on this kernel.
- [The diagnostic](artifact/diagnose.py) captures the machine passes, checks that tracing leaves the object unchanged, and reruns with alternative LLVM options. It retains just the relevant machine operations. Positions in the paper start at one. The permutation and issue cycles in the data start at zero.
- [The pipeline comparison](artifact/pipeline.cpp) decodes the machine words and changes the LLVM-MCA pipeline constructor. [The checker](artifact/paired.py) requires agreement with the command-line timeline in each default model. The M4 model's scheduling data are held fixed, but several simulated stages change together.
- [The primary data](artifact/data/orders.json), [pass evidence](artifact/data/diagnosis.json) and [paired issue records](artifact/data/pipelines.json) are from LLVM 21. [LLVM 23](artifact/data/llvm23/) reproduced the records apart from the tool version strings. The second version is a replication on the same input.

## Native check on Apple silicon

Use an Arm64 macOS worker. The generated assembly is Mach-O specific. Inspect it, link the functions, compare the linked words with their frozen values and then execute the test. Use a fresh executable. Run the same correctness checks under ASan and UBSan in a separate build.

```sh
clang++ -std=c++20 -O3 -DNDEBUG artifact/native.cpp artifact/kernel.cpp \
  build/orders/run.s -o build/native
python3 -B artifact/check_native.py build/orders/orders.json --binary build/native
build/native > build/native.csv
python3 -B artifact/check_native.py build/orders/orders.json \
  --measurements build/native.csv > build/native.json
```

The [recorded rounds](artifact/data/native.csv) retain every sample, including outliers. In the [native summary](artifact/data/native.json), positive percentages mean less time. The field `order` compares the proposed order with its matched register-only control, `rename` compares control with stock and `overall` compares the proposal with stock. Results include call and loop overhead. The labels a53, a55 and m4 identify the compilation target. All these native timings are from the M4.

## Related evidence

The [blind leaf study](../docs/dispatch-results.md) and [recursive study](../docs/hierarchy-results.md) describe the generators, selection filters, counterexamples and bounds. The [compiler data](artifact/data/compiler/) support the separate Clang 23.1.7 frontend measurements in section 10. They include summary counters and workload pairs, without private source trees or build paths.

Both compiler comparisons used eight alternating rounds on a shared M4. Each reduction is the median of the per-round reductions in total work over the same jobs. Elapsed time improved in seven rounds for the 16 fresh jobs and five for the 21 reference jobs. Header serialization alone showed mixed results. In the separate 24-round check on four headers, elapsed time improved in 13 rounds, so we draw no reliable conclusion about header speed. No hardware stall counter measurement was available.

This is a project preprint. The two quoted remarks are from the design discussion with ChatGPT. The project byline identifies the repository and does not assign personal authorship.
