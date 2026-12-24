# stx_priroda

The [stall level](docs/stalls.md) orders whole windows by strands of work, with bounded costs and reserved storage.

The [live scheduler](docs/ready.md) chooses the next instruction from a compiler's ready queue. It carries a second clock for possible transport delays, with stable incoming order on ties. The [Clang experiment](https://github.com/malkuth-software/stx_analysis/tree/main/scheduler) measures both compile cost and the resulting program.

**[When an Early Load Matters](paper/priroda.pdf)** · [TeX and reproducibility files](paper/README.md). The revised paper traces the project from slow builds to a 19-operation graph with ten million dependency-valid orders. It shows why LLVM reproduced the original Arm64 order and how ideas from job shops, cutting stock and railway dispatch shaped Priroda. A separate experiment tests what an out-of-order processor can hide.

Turn a fixed instruction stream into a reusable cost model. Ask what changes if a call moves, a load arrives earlier, an ordering dependency is added, or a helper is replaced. The encoder returns a price and leaves the order and source alone.

The [hierarchy solver](docs/hierarchy.md) reuses the same dispatch rule inside a window, between groups and around calls. It prices a shared child once, charges each invocation, and checks proposed layouts by full replay. [The nested studies](docs/hierarchy-results.md) separate proven minima from empirical improvements and the cost of carrying live values through calls.

The optional [dispatch component](docs/dispatch.md) proposes an issue order for a branchless scene of up to 29 operations. It uses a reverse pass over dependencies and one forward dispatch under either of the two fixed machine budgets. [The paired study](docs/dispatch-results.md) covers a million graphs with certified optima and another million with unrestricted costs. It includes misses, independent replay and timings on two physical hosts.

[How it works](DESIGN.md) · [Input and queries](docs/format.md) · [Clang study](docs/clang.md) · [C++ API](include/stx_priroda/program.hpp) · [Companion inspector](https://github.com/malkuth-software/stx_analysis)

## Run on a build worker

The engine and CLI require C++20 and CMake 3.20 or newer. Python is optional for the CLI tests and corpus runner. There is no LLVM dependency in this repository. The companion inspector lowers Clang IR to the input format.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 2
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/out"
out/bin/stx-hierarchy arm64 examples/nested.flow --verify --frames --save out/nested.dna
out/bin/stx-dispatch arm64 examples/shuffleboard/shuffled.flow
out/bin/stx-dispatch x86_64 examples/shuffleboard/shuffled.flow
out/bin/stx-priroda encode arm64 examples/anchors.flow out/calls.dna
out/bin/stx-priroda inspect out/calls.dna
out/bin/stx-priroda ticker out/calls.dna 2
out/bin/stx-priroda query out/calls.dna 3
```

The last command keeps the index loaded. Enter one request per line, or pipe multiple requests. Every answer refers to the same baseline.

```text
limits 2 1
move 2 1 0
move 2 1 5
retime 2 2 2
replace 0 1
```

[The example](examples/anchors.flow) has two independent loads separated by a call. Body 3 invokes body 2 twice. On the Arm64 contract, moving the call to gap zero lets the loads overlap. The root estimate falls from 57 to 43 units. Moving it to gap five crosses a consumer and is refused. The x86-64 contract permits both load starts in one tick, giving 41 units. These are model units.

## Replace only a helper

```sh
out/bin/stx-priroda encode arm64 examples/revised.flow out/revised.dna
out/bin/stx-priroda revise out/calls.dna 3 0 out/revised.dna 0
```

Only the replacement body is newly encoded. Priroda uses its difference in cost and the number of visits to the original helper from the selected root. Both versions must declare the same reviewed contract. A different path, effect, calling convention or return shape can invalidate the comparison. The engine never equates two functions merely because their geometry matches.

## What is cached

- The cost of each ordered prefix, each suffix and each neighboring pair of pieces with the separating call removed.
- Every site's arrival, completion, wait source, downstream cost and strongest alternative path. For each positive service the ticker exposes how much extra time is hidden and how much time can be recovered.
- Named data dependencies, service classes, call bindings, register banks, surviving values and movement bounds.
- Exact equality of the modeled structure behind each dictionary hit. Different functions retain distinct identities.

One call-move time query takes constant work after encoding. The pressure calculation additionally visits the changed argument lifetime boundaries. Repricing a version of a shared helper does not re-encode its callers. The CLI reports the elapsed charges, local pressure, known and opaque work separately. Read [the limits](docs/format.md) before interpreting a move.

## Measured scope

For 891 Clang 23.1.7 translation units, 1,853,216 ordered block records shared 407,178 Arm64 encodings. The saved images occupied 105.3 MB in total. From prepared flows the median indexing time was 2.08 seconds on the M4. A warm in-process call-move query in the evenly spaced sample averaged 9.42 ns per query at the median batch versus 131.58 ns for full forward replay. This measures accounting cost. It is not a claim about how fast Clang runs or how fast its output runs. [Inputs, exclusions and measurements](docs/clang.md).

For a sanitizer build use a separate directory and add `-DSTX_SANITIZE=ON`. The installed library is available as `STX::stx_priroda` through CMake's `find_package(stx_priroda CONFIG REQUIRED)`.
