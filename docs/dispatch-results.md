# Recovering the timing and storage of shuffled dependency graphs

**One forward dispatch after a reverse dependency pass recovered both known optima in 99.29% of nontrivial Arm64 cases and 99.73% of nontrivial x86-64 cases.** These are results for a synthetic workload with certified optima, under two fixed mathematical models. A second, less restricted million found meaningful limits. Neither experiment measures the runtime of a program compiled with the proposed order.

[Implementation](../src/dispatch.cpp) · [API and examples](dispatch.md) · [Frozen protocol](dispatch-study.md) · [Generator](../bench/shuffle/cases.cpp) · [Independent verifier](../bench/shuffle/audit.cpp)

## What was tested

Commit [950f0f1](https://github.com/malkuth-software/stx_priroda/commit/950f0f123836d403c4f2f331451961364dbac5f9) fixes the algorithm, generator, grading and seeds. Two populations, each with one million different graphs, have 50,000 cases at every size from 10 to 29 operations. Each graph has a single result and an integer dependency network of read-only loads, computation, multiplication and division. Each input was randomly renumbered and each legal shuffle drawn once. The two budgets saw the same inputs. No search over orders or answer-key handoff occurs in dispatch.

The production API returns a proposal or an explicit failure. For this study each result was scored unconditionally, with refusals counted as misses. None of the scores take the best of several attempts. The three rules were measured independently. The command line's preference for keeping a feasible input on a regression or a tradeoff is outside the scores.

### Certified population

The generator produced 12,462,842 proposals to obtain one million different accepted graphs. Of those proposals, 11,457,393 lacked the required certificate or shared result and 5,449 matched an excluded or already accepted signature. **Only about 8% of proposals qualified.** This is an important limitation. The generator favors low-pressure graphs with an attainable time lower bound under both contracts. It does not characterize arbitrary code.

The lower bound on completion combines critical paths with finite launch capacity. The minimum storage is at least the number of live inputs. A separate feasible witness meets both limits exactly. Any other valid ordering with the same two costs earns full credit. Of the legal shuffles, 4,596 left the witness operation order unchanged. The primary score excludes every already-optimal input, including different orders with the same costs.

| Frozen slack rule | Arm64 | x86-64 |
|---|---:|---:|
| Already optimal on both measures | 99,051 | 140,917 |
| Inputs needing recovery | 900,949 | 859,083 |
| Recovered both from that subset | 894,523 | 856,752 |
| **Joint recovery on that subset** | **99.28675%** | **99.72866%** |
| Reached minimum time, all cases | 996,458 | 998,682 |
| Reached both minima, all cases | 993,557 | 997,665 |
| Within one tick of minimum time | 999,976 | 999,996 |
| Largest time gap | 2 ticks | 2 ticks |
| Storage refusals | 0 | 0 |
| Slower than a feasible input | 38 | 0 |
| Both minima at length 29, out of 50,000 | 49,716 | 49,909 |

### Open population

The same generator framework allowed new live ranges during the computation, removed the earliest-ready lane bias and accepted graphs regardless of timing, forks or pressure optimality. There were 1,000,121 proposals, with 121 repeated or excluded signatures. The initial construction still guarantees a feasible witness. It supplies a comparison point but may be slower than the optimum.

| Frozen slack rule | Arm64 | x86-64 |
|---|---:|---:|
| Reached time lower bound | 916,608 | 911,816 |
| Within one tick of time lower bound | 986,183 | 963,083 |
| Reached both lower bounds | 270,730 | 287,221 |
| Matched or beat witness finish | 998,160 | 987,609 |
| Ended without a schedule | 73 | 9,959 |
| Restored a violated input budget | 4,819 | 112,032 |
| Slower than a feasible input | 1,186 | 948 |

Hitting the time bound proves a minimum finish for those cases. Missing either lower bound is inconclusive. In particular, a graph may require more live values than it had on entry. The joint-bound row counts sufficient certificates. The true fraction of optimal orders in this population remains unknown. A storage refusal means this dispatcher got stuck. A feasible order exists in this population.

The three policies expose the cost of protecting storage. Percentages below include the whole relevant million, so they have different denominators from the primary recovery score.

| Rule | Certified both, Arm / x86 | Open minimum time, Arm / x86 | Open both bounds, Arm / x86 |
|---|---|---|---|
| Longest chain | 83.49% / 84.36% | 94.41% / 92.46% | 14.69% / 16.43% |
| Conserve | 99.36% / 99.77% | 51.07% / 55.13% | 27.07% / 28.72% |
| Slack | 99.36% / 99.77% | 91.66% / 91.18% | 27.07% / 28.72% |

Longest chain is stronger on open-case timing alone. Unconditional storage conservation sacrifices too much time in that setting. Slack retains nearly all the joint certificates and cuts the number of open-case slowdowns relative to conserve from 98,656 to 1,186 on Arm64 and from 89,676 to 948 on x86-64.

## Runtime of the dispatch component

Single-threaded C++20 release builds used Clang 23.1.7 on an Apple M4 and Clang 21.1.8 on an Intel Core i7-1165G7. The host runs the algorithm. The modeled target sets the resource limits. Each host evaluated both models. The table shows each host's corresponding model. The input was resident. Fresh means preparing a scene from the tape and returning an order, including input checks. Prepared reuses a compiled scene but makes the scheduling decisions again. Neither includes parsing, generating a test case, finding a certificate or grading a result.

| Host and model | Population | Fresh mean | Prepared mean | Individual fresh p95 |
|---|---|---:|---:|---:|
| [M4, Arm64](../evidence/dispatch/paired-arm.csv) | Certified | 0.489 µs | 0.261 µs | 0.584 µs |
| M4, Arm64 | Open | 0.526 µs | 0.286 µs | 0.625 µs |
| [NUC, x86-64, quiet run](../evidence/dispatch/paired-three.csv) | Certified | 0.867 µs | 0.405 µs | 1.170 µs |
| NUC, x86-64, quiet run | Open | 0.966 µs | 0.492 µs | 1.336 µs |

Means use all one million calls grouped into batches of 200. Individual percentiles use 5,000 separate calls including clock overhead. Other jobs on a shared worker affect the measurements. The [first NUC run](../evidence/dispatch/paired-one.csv) and [second NUC run](../evidence/dispatch/paired-two.csv) overlapped other activity. Fresh x86-64 means on those runs were 1.77 and 1.77 µs on certified inputs, and 2.12 and 1.23 µs on open inputs. The reported quiet NUC run was the third run. These figures do not establish a hard upper latency limit.

The [separate A/B/B/A check](../bench/shuffle/compare.py) restored general vector-bank bookkeeping on the same scalar inputs, then compared 60,000 development cases. All non-timing fields agreed. For the native model on each host, median batch cost of a fresh graph fell from 509 to 496 ns on the [M4](../evidence/dispatch/arm-abba/results.json) and from 976 to 949 ns in the [quiet NUC repeat](../evidence/dispatch/x86-abba-repeat/results.json). The [earlier NUC run](../evidence/dispatch/x86-abba/results.json) showed a slight increase from 1,101 to 1,106 ns. These small timing differences are sensitive to system load.

## Validation and failure cases

On each host, all 3,989,968 complete proposals from the primary policy passed independent checks for permutation integrity, dependency order, resource timing and peak storage. Each was also re-encoded with the existing Priroda engine. The remaining 10,032 attempts reported storage failure. Every non-timing field and per-size order checksum matched across hosts and repeats. These are deterministic implementation checks and do not imply the model is an accurate hardware simulator.

- [Certified case 274840](../evidence/dispatch/cases/certified-274840.flow) has a 28-unit witness. The Arm64 proposal improves 33 to 30 but still misses by two.
- [Open case 93](../evidence/dispatch/cases/open-93.flow) has a 53-unit, six-value witness. The x86-64 rule reaches a blocked frontier while Arm64 finishes in 35 with seven live values.
- [Open case 540](../evidence/dispatch/cases/open-540.flow) starts at 24 and returns 25 with unchanged peak on both budgets. The CLI keeps the original.
- [Open case 272](../evidence/dispatch/cases/open-272.flow) trades a slower x86-64 finish for one fewer live value. The CLI reports the tradeoff.

The study exercises abstract integer operations. A separate randomized differential test covers 1–29 sites, mixed banks, stores, constants, repeated inputs and multiple exports. It is outside the recovery benchmark. The next evidence needed for integration is behavior under real incoming register reservations, arrival times and downstream demands. The result does not establish a Clang build improvement.

## Reproduce

Use a build worker with CMake 3.20+, a C++20 compiler and Python 3.9+ for analysis.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build -j 2
ctest --test-dir build --output-on-failure
build/priroda-million paired 1000000 20261222 all > paired.csv
python3 -B bench/shuffle/summarize.py paired.csv --compare evidence/dispatch/paired-arm.csv
build/priroda-recover 1000000 20261222 open 93 > case93.flow
build/stx-dispatch x86_64 case93.flow
python3 -B bench/shuffle/compare.py build/libstx_priroda.a comparison
```

Use fresh output paths. Case indices are zero-based. The recovery command replays the generator, including exclusions and duplicate filtering. The benchmark keeps the witness away from the dispatcher. A second build with `-DSTX_SANITIZE=ON` runs the tests with address and undefined-behavior checks. The full million-case timings use the release build.
