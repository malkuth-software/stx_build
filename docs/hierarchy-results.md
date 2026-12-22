# What recursive dispatch recovered

We tested two different questions. Can the solver find a **known best finish** through several levels? Can it **improve a rearranged order** when the caller itself is irregular and no best order was supplied? The second test turned out to be a much stronger test of storage management.

## A million known answers

A [generator](../bench/nested.cpp) uses the certified leaf family from the [earlier study](dispatch-study.md) with seed 2026122307. It accepts distinct dependency signatures with a known time and live-value optimum under both contracts. The solver receives the scrambled leaf only. The leaf has 10 to 29 integer operations. These leaves have already passed a strong selection filter. The new seed and the shared wrapper construction do not establish generality.

Two to five distinct wrapper levels each contain two independent, read-only loads separated by a draining child call. The loads last 2–17 units. The wrapper combines the loads and the child result. A separate root calls its last wrapper twice, passing the first result to the second. Depth ranges from four to seven. All results below count the whole population, including easy cases. There are 5.5 million definitions counted across graphs, ten million dynamic invocations and 76 million expanded events per model. Each solver sees the same million graphs.

For a load of length d and overhead h the time bound is child + h + d + 2, plus one tick for Arm64's second load. The call can run first, then the two loads together under the memory issue rule. The two root invocations each add one tick. The constructive witness fits the leaf's initial live count. The benchmark independently checks the computed lower bound against this expression. It also checks original and selected clocks, waits, live counts, operation counts and inherited savings.

| Whole root | Arm64 | x86-64 |
|---|---:|---:|
| Reached the time minimum | 996,630 | 998,736 |
| Reached time and storage minima together | 994,246 | 997,986 |
| Missed the time minimum | 3,370 | 1,264 |
| Original total | 285,858,986 | 284,667,534 |
| Selected total | 212,769,646 | 205,258,730 |
| Independent minimum total | 212,755,912 | 205,253,882 |
| Saved inside leaves, multiplied by visits | 13,611,754 | 12,931,218 |
| Saved by the outer layouts | 59,477,586 | 66,477,586 |

Every wrapper moved its call, 3.5 million static moves. [Full aggregate](../evidence/hierarchy/hierarchy-million.jsonl). The measurements here used [fcd1d7e](https://github.com/malkuth-software/stx_priroda/tree/fcd1d7e133e14cadcc3a5001cd1967b3d9f5a025), before the separate frame ledger. On that revision a 100,000-case prefix averaged 25.68 µs per complete Arm64 hierarchy on [Apple M4](../evidence/hierarchy/nested-mac-final.jsonl) and 56.93 µs per x86-64 hierarchy on [Intel i7-1165G7](../evidence/hierarchy/final.jsonl). The full Linux run averaged 57.44 µs under the x86-64 budget.

## A million irregular callers

[This generator](../bench/forest.cpp) creates unfiltered graphs from distinct seeds with four to seven levels, two to six live integer lanes, irregular use and fan-out, occasional bodies spanning multiple windows, and up to two calls per level. A second call may share any prior body. It mixes independent, ordered and fixed calls with pure computations, table reads, multiplies and divides. Each service feeds an output. There is no witness order, and no assumption that different seeds have unique topology.

The benchmark concretely interprets the original and selected programs on one generated input per graph. It compares their returned values and verifies timing, storage and accounting independently. Across 5.5 million definitions, 13,687,096 dynamic invocations and 345,521,369 operations per budget there were zero mismatches. An independent reference also solves the fixed-order boundary storage problem over all available register counts for each bank. This test covers the declared symbolic calls and the concrete test interpreter. It cannot validate arbitrary native transformations.

| [Full run with saves enabled](../evidence/hierarchy/forest-million.jsonl) | Arm64 | x86-64 |
|---|---:|---:|
| Better finish before pricing saves | 999,358 | 999,137 |
| Better at the root after inheriting children | 855,872 | 824,795 |
| Improvement entirely inherited | 143,486 | 174,342 |
| No time improvement | 642 | 863 |
| All nested values fit without saving | 16,193 | 2,217 |
| Ordinary time certificates | 220 | 29 |
| Ordinary joint certificates | 13 | 2 |
| Saved within windows | 93,851,682 | 97,645,513 |
| Saved between groups | 4,758,120 | 2,771,418 |
| Saved in the call pass | 5,198,671 | 5,823,228 |
| Total unpriced reduction | 9.62% | 9.94% |
| Save/restore pairs before | 18,951,396 | 27,506,183 |
| Save/restore pairs after | 18,732,432 | 27,245,959 |
| With transport, before | 1,268,138,033 | 1,344,145,342 |
| With transport, after | 1,162,139,920 | 1,235,302,943 |
| **Reduction with transport** | **8.36%** | **8.10%** |

The transport scenario charges each save two ticks and its reload eight, consistent with the inspector's ordinary store and load weights. This assumes serialization and one operation in each direction per slot. It makes no cache or ABI prediction. All local frames fit the bank capacities. The low number of certificates is real. The certificates require full residency and the bound may be loose. A decrease in cost does not imply optimality.

The first 100,000 cases exposed the importance of the storage contract. With [full residency required](../evidence/hierarchy/forest-resident.jsonl), 1,273 Arm64 and 155 x86-64 roots improved beyond their children. With the [frame rule](../evidence/hierarchy/forest-frames.jsonl) the same counts rose to 85,725 and 82,635. Each use of the rule requires that neither bank's save count increase. The million-case total includes that development prefix. It is a scale test.

## Reproduction

Use a designated build worker with the [normal release build](../README.md). The native timer covers a call to `hierarchy::solve` including construction of the selected program. It excludes input registration, independent expansion, concrete interpretation, grading, output and destruction of the returned solution. These are arithmetic means on shared hosts. The irregular Linux run averaged 185.01 µs for Arm64 and 180.40 µs for x86-64 per full graph. That cost is separate from speed of compilation and speed of an emitted executable.

```sh
build/priroda-nested 1000000
build/priroda-forest 100000 resident
build/priroda-forest 100000 frames
build/priroda-forest 1000000 frames
python3 -B bench/hierarchy_results.py
python3 -B bench/hierarchy_results.py --pair 30
```

The two platforms used LLVM 23.1.7 on macOS Arm64 and 21.1.8 on Linux x86-64 with C++20 and CMake Release. The [implementation and proof](hierarchy.md) describe the budgets and admissible transformations. The [Clang application](https://github.com/malkuth-software/stx_analysis/blob/main/docs/recursive.md) measures actual compiler work separately.
