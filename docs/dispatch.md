# Dispatching small, straight-line scenes

The [dispatch component](../include/stx_priroda/dispatch.hpp) proposes one order for a bounded dependency graph. The original cost engine continues to price fixed orders independently. Neither component changes source or the production compiler. [Read the results](dispatch-results.md) and the [study protocol](dispatch-study.md).

## Try it on a worker

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 2
ctest --test-dir build --output-on-failure
build/stx-dispatch arm64 examples/shuffleboard/shuffled.flow
build/stx-dispatch x86_64 examples/shuffleboard/shuffled.flow
build/stx-dispatch arm64 examples/shuffleboard/reference.flow
build/stx-dispatch x86_64 evidence/dispatch/cases/open-93.flow
```

The command processes a single [flow](format.md) body. Each returned number identifies a zero-based site in the original order. A proposal is never applied automatically. The command selects a proposal if it restores a violated budget or improves a metric without worsening the others. Otherwise it retains a feasible original and reports any tradeoff. An unavailable proposal with no feasible input is unresolved. The study scores the raw proposal, with no retention or fallback credit. A model result confers no permission to change program semantics.

The [19-operation challenge](../examples/shuffleboard/shuffled.flow) and [reference](../examples/shuffleboard/reference.flow) express the same dependency graph. The [C++ arithmetic](../examples/shuffleboard/scene.cpp) is descriptive. The input order is specified by the flow, independently of compiler lowering. The dispatcher receives only the shuffled file.

| Model | Shuffled finish / peak | Proposed finish / peak | Minimum finish / peak |
|---|---:|---:|---:|
| Arm64 | 43 / 7 | 36 / 5 | 36 / 5 |
| x86-64 | 40 / 7 | 35 / 5 | 35 / 5 |

The x86-64 input exceeds its six-value limit. All five parameters are live at entry. The two endpoint loads require eight ticks each. Their joint result cannot arrive before tick nine on Arm64 or eight on x86-64. The chain through span, moment, adjustment, response, numerator, ratio, scaled and score adds 27 ticks. Reaching both lower bounds proves optimality for this fixed scene.

## Why three policies

- `longest` first uses the earliest launch. When start times tie it prefers the greatest remaining dependency length.
- `conserve` prefers an operation that can avoid expanding either bank beyond its initial count, even if that requires waiting. This works well on the planted population and can cost a great deal of time elsewhere.
- `slack` is the default. It compares the earliest dispatch with an alternative that keeps the live count at or below the entry peak. It can defer the first operation only while there is enough projected time left to launch it, allowing one extra tick if the alternative takes the last suitable start slot. Once a peak exceeds its entry count, the policy uses the ordinary time priority. Exact ties follow the incoming site number.

The comparison uses the greatest known finish lower bound from dependency lengths, entry dates and operations already launched. Other jobs can still consume the apparent slack. All three methods can miss a feasible or optimal schedule. The deadline check is local. It never reorders a second time or tries a different policy on failure.

## Representation

A site is ready to enter the frontier as soon as every producer has an assigned start date. Keep a second date for when the operands actually become available. The reverse pass computes the latency of each operation plus the maximum downstream latency of a consumer. Remapping the input order preserves this quantity.

The hot path holds pending sites, the frontier, unit classes, future readers and last readers in bit masks. A register can be reused on a last read in its own bank. An operand mentioned twice in one instruction still has one lifetime. A permanent reader represents an export. Ordered stores introduce timing dependencies without introducing register reads. A 64-bit key compares the next admissible start tick, descending downstream length and incoming site number. No per-tick scan of an idle interval is needed. Scalar-only graphs use a kernel without vector-bank updates.

Preparation walks operations and dependencies. Dispatch makes exactly one commitment per operation on success. Each commitment reduces over the currently eligible sites, so the worst-case number of candidate visits for 29 operations is 435. Fixed arrays bound storage, and neither preparation nor scheduling requires a heap allocation. The current ABI uses C++20 and exports a separate `STX::stx_priroda_dispatch` CMake target.

```cpp
stx_priroda::dispatch::Scene scene{};
const stx_priroda::dispatch::Validation valid = scene.prepare(tape);
if (std::holds_alternative<std::monostate>(valid)) {
    const stx_priroda::dispatch::Result result = scene.schedule(
        stx_priroda::Architecture::arm64, stx_priroda::dispatch::Policy::slack);
    // Read the Order or Failure variant before using any site IDs.
}
```

The caller owns the tape and the result. A prepared scene retains its own compact data. A failed preparation invalidates the previous scene. After successful preparation the same scene can be queried with a different architecture or `Entry`, including per-parameter availability and unrelated carried values. A carried value already named in the tape must not be counted again. Entry times can delay issue but named live inputs still occupy storage from the start. Different forms of the computation require freshly prepared scenes.

## Limits

One to 29 operations, up to 16 parameters, 1,305 input occurrences, 45 exports, and positive charges up to 1,048,576 ticks. Arrival dates are bounded by the same limit. Integer and vector banks are distinct. The accepted operations are ordinary computation, multiply, divide, read, write and data selection. A store has no returned value. All reads respect preceding stores, and each store follows earlier memory operations. The caller must supply a valid topological tape, all required data dependencies and an accurate effect classification. Calls, control transfers, barriers, structural markers, unknown register classes and unsupported interface shapes are refused. The cost engine's broader input language is unchanged.

The component models abstract issuance and live values. It has no knowledge of hardware register aliases, tied operands, speculation, exceptions, target-specific lowering or spill cost. It is suitable for experiments on a declared region, with execution legality checked separately.
