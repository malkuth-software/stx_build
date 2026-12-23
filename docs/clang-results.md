# Two source changes in Clang 23.1.7

The [recursive scan](recursive.md) gave us two ways to choose what to change. One was a call whose location in its caller mattered. The other was a loop doing much more work than its number of queries suggested. We then changed C++ source, rebuilt Clang and tested it. **Priroda did not emit the patch or replace LLVM's machine scheduler.** A reviewer chose the transformations after inspecting the rankings and the contracts.

## Protecting the result

The [patch generator](../bench/clang_refactor.py) writes an isolated VFS overlay and a conventional diff. The selected variant is `indexed`. It changes Clang's `Diagnostic.h`, `Diagnostic.cpp` and `SourceManager.h`. It leaves the ordinary code generator intact. Its diagnostics-engine field changes C++ layout. Use a consistent rebuild of every consumer. Do not drop the patched archive into an existing build. [Reproduction commands](clang-reproduction.md).

## Does the compiler run faster?

On the **16 fresh jobs**, the paired median favored the changed compiler by **1.60% in elapsed time**, **3.42% in retired instructions** and **2.32% in cycles**. The instruction count improved on all 16 jobs at the per-job median. Fourteen improved on wall time. This study does not establish the project's 10% target.

| Final patch versus stock | Jobs | Wall time saved | Instructions saved | Cycles saved |
|---|---:|---:|---:|---:|
| Syntax checks | 8 | 3.18% | 4.81% | 3.26% |
| Object compilation | 6 | 1.51% | 2.07% | 1.68% |
| Header serialization | 2 | −2.54% | 0.35% | −0.56% |
| **All 16** | **16** | **1.60%** | **3.42%** | **2.32%** |

[Fresh job summary](../evidence/recursive/confirm-summary.json) and [128 pairs](../evidence/recursive/confirm-pairs.jsonl). Elapsed time fell in seven rounds, varying from a 1.38% increase to an 8.08% decrease. Instruction reductions ranged from 3.31% to 3.50% across all eight. Maximum reported memory footprint over all invocations was 553,501,560 bytes for stock and 554,025,848 bytes for the patch. The largest per-job instruction reduction was 9.02% compiling DiagnosticIDs.cpp to an object, which also saved 6.06% elapsed at the paired median.

The worker was an Apple M4 running macOS on Arm64, shared with other work. The measured compilers are Clang 23.1.7 built with the same release flags and bootstrap compiler. Both build directories were independent. The harness first compares each output to stock, then rotates the first job each round, alternates stock and trial order for each job, and checks every timed output again. It compares file bytes by digest along with stdout, stderr and success. All comparisons matched. PCH generation disables timestamps. The timer excludes hashing, warm-up and summary generation. It includes process startup and the same external timing wrapper on both sides.

Each percentage is the median over rounds of 100 × (1 − trial sum / stock sum) for the specified group. Do not divide the two independently reported time medians or average the rows. The timing harness uses elapsed time around the compiler process and macOS `time -lp` for retired instructions, cycles and peak footprint. A negative number means a regression. The experiments measure serial compiler jobs. They do not estimate the elapsed time of building the entire LLVM tree in parallel.

## The first change moves work out of the callee

`DiagnosticsEngine::DiagStateMap::lookup` ranked second for weighted savings from grouping and call placement under both budgets. Its callee `getFile` was third in total modeled work. The rankings suggested investigating the boundary. The actual refactor removes redundant tree searches and avoids a second lookup for a source range already in hand.

- Remember one successful map lookup. The observer points to one map entry. Insertion keeps its address stable. Clear the observer before clearing the map in either reset mode. Compare the full file identity before accepting a hit. The relaxed atomic protects only the observer access. It does not grant concurrent mutation or lifetime safety to the surrounding Clang objects.
- Cache the file, never a diagnostic severity. A pragma can change the answer within the same file. An offset at or beyond the final transition uses the last state. Earlier offsets still go through the original search.
- On a match with the last local half-open source interval, reuse its base offset. A miss follows the existing slow lookup and entry checks, including loaded locations.

Two placements used byte-identical layout headers. The `combined` version checked the map entry inside `getFile`. The `caller` version checked it before entering that routine. On the eight selection jobs the caller version used 0.164% fewer retired instructions at the median across four rounds. Its median paired elapsed time increased 3.07% and its cycle count increased 1.68% in that comparison. We chose the placement by retired work. The [placement report](../evidence/recursive/placement-summary.json) labels the first patched build as the comparator. It is **not** a stock comparison.

The dedicated instrumented builds counted the same 8,430,088 lookups. Entries to `getFile` fell from [8,621,686 on stock](../evidence/recursive/stock-visits.json) to [795,858 with the caller check](../evidence/recursive/caller-visits.json), a reduction of 90.77%. These are routine entries, including internal calls, rather than unique files. The first patch on the [21 evaluation jobs](../evidence/recursive/held-summary.json) saved a median 1.31% of retired instructions, 1.08% of cycles and 1.97% of elapsed time. Seven of eight rounds were quicker.

## The second change removes repeat work inside a loop

The heaviest observed routine was an instantiation of LLVM's map lookup for a file ID and its included location. We tested two alternative explanations.

1. The separate source-order cache stops admitting ordinary entries once it has 300 pairs. Starting a new generation on a full miss at [300](../evidence/recursive/probes-rolling.json) and [16,384](../evidence/recursive/probes-deeper.json) gave the **same** query and probe counts as the [caller build](../evidence/recursive/probes-caller.json). Neither experiment went into the selected patch.
2. The included-location table itself uses a file ID whose usual hash is its integer representation. The table masks the low bits for its initial bucket and walks forward on a collision. The 203,862 measured lookups reached the advance instruction at `DenseMap.h` line 780 a total of 288,098,863 times. The problem was the cost of executing one query. The same site also led the subsequently added [repeated-work ranking](../evidence/recursive/arm64-repeat.json).

The patch changes only the included-location table's key policy. It uses LLVM's existing unsigned 64-bit integer mix to select the starting bucket and inherits exact equality on the original FileID. It keeps the same values, insertion logic, occupancy policy and invalidation. Other FileID tables keep their original policy.

| Selection workloads | [Stock](../evidence/recursive/probes-stock.json) | [Combined final patch](../evidence/recursive/probes-indexed.json) |
|---|---:|---:|
| Included-location queries | 203,862 | 203,862 |
| Linear bucket advances | 288,098,863 | 482,126 |
| Extra steps per query | 1,413.21 | 2.36 |

The extra step count fell by 99.83%. This is specific to the measured file-ID sequences. The extra mixing work can be unhelpful on a distribution with few collisions.

## What changed in the two translation units

For [the same eight runs of the workload](../evidence/recursive/translation-prices.json), instrument one translation unit at a time and weight each optimized block by its count. These are local profiles of `Diagnostic.cpp` and `SourceManager.cpp`. The sums below cover both. The compiler itself is much larger. The inputs, pass boundary and anchor sequence determine these numbers.

| Metric | Stock | Final patch |
|---|---:|---:|
| IR sites multiplied by visits | 9,696,797,082 | 2,889,656,130 |
| Load sites multiplied by visits | 1,262,170,156 | 386,910,567 |
| Branch sites multiplied by visits | 1,405,924,682 | 389,934,313 |
| Modeled wait including terminal drain | 15,525,822,590 | 4,470,725,398 |

A block's wait here is elapsed time minus fixed drain charges, with nested contributions removed. It includes useful operand latency, exposed gaps and the final outstanding work. It does not measure a processor stall event. The branch counts include unconditional branches. No branch-miss rate is inferred. The M4 counter trace did not produce a usable export. The Linux worker did not permit performance event access. No permission settings were changed.

## Checks against stock

The two full builds used the same compiler release, SDK and configuration. All [4,788 compile database entries](../evidence/recursive/indexed-commands.json) matched after normalizing build prefixes and the selected overlay. These are configuration entries. The builds targeted Clang and its resource headers.

- [Upstream tests](../evidence/recursive/clang-suites.json) matched by name across Lexer, Preprocessor, Modules and PCH. Each had 1,720 passes, two expected failures and 36 unsupported tests. Four stock tests initially lacked c-index-test. They all passed once that tool was built. No other status was overridden.
- The same BasicTests plus five added cases had 118 passes and three assertion-dependent skips in each release build. They cover diagnostic transitions and reset, shared root behavior, local range boundaries, and 4,096 expansions with holes and reset.
- [Thirty additional comparisons](../evidence/recursive/indexed-equivalence.json) checked output, severities, macros, nested includes, preprocessing, object bytes and cross-reading precompiled headers.
- We compiled the [known-answer Priroda benchmark](https://github.com/malkuth-software/stx_priroda/tree/fcd1d7e133e14cadcc3a5001cd1967b3d9f5a025) with both compilers. The [twelve object files and linked 230,984-byte executable](../evidence/recursive/product.json) were identical. Six pairs of runs with 10,000 graphs per budget gave the same answers. Variations in their timing illustrate run-to-run noise. No generated-code speedup is claimed.

These tests cover selected behavior. They do not establish compiler-wide equivalence, a full self-hosting bootstrap, or any speedup outside these workloads.
