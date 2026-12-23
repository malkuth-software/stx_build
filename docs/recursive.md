# Pricing a workload through its callers

The useful question is **which waits survive when this work is called repeatedly?** The inspector links the [Priroda hierarchy](https://github.com/malkuth-software/stx_priroda/blob/main/docs/hierarchy.md) to counts from a real workload. You get a map back to the source for possible refactors. The command does not edit the program.

## Run

Use the matching LLVM tools, `stx-extract`, `stx-count`, `stx-flow` and `stx-hierarchy` on the worker's PATH. A scan directory contains `index.ndjson` and the original numbered .bc and .jsonl files from `stx-analysis scan --keep`. The profiles directory has one counters-only .txt file per workload. Use a fresh output directory.

```sh
stx-analysis recursive scan profiles results-arm --arch arm64 --feedback
stx-analysis recursive scan profiles results-x86 --arch x86_64
stx-analysis recursive scan profiles results-frames --arch arm64 --frames
```

- `summary.json` separates all static rows, observed rows and per-workload totals. Only the exclusive elapsed contributions add.
- `observed.jsonl` retains the original site locations, opcodes, source identities, per-workload counts, proposed permutation, call bindings and price at each level. It can contain project-private information.
- `nested.json` ranks by higher-level savings, repeated work, all work, local savings and inherited changes. A moved call carries the original site, proposed position and adjacent sites in the proposed order. The locations can be inlined debug locations. Check their source meaning and side effects. No row authorizes an edit.
- `--feedback` runs one further pass with observed per-invocation costs guiding eligible external-call priorities. The new results are under `guided/`. Neither the unknown cost nor its uncertainty is silently replaced by a measured mean.
- `--frames` admits saving live values across bound calls. It reports each bank's save and restore pairs separately. Child pairs are subtracted before weighting a parent. An unresolved subtree or a frame that cannot fit locally contributes to `unpriced_frame_visits`. Pair counts cover only blocks with complete before and after prices. This option changes neither the architecture budgets nor the meaning of the elapsed clock.

A trusted `--flows DIR` can reuse the exact .flow exports of those modules. Otherwise the inspector exports one module at a time. A changed compiler, bitcode, site map or lowering policy requires fresh inputs. Stop on an error even if a partial directory exists.

## Make a counter build

For each retained optimized module, use its **numeric compilation-database row** as its unit. Here is the instrumentation for row 12. The facts, flow and counters must all start from the same uninstrumented bitcode.

```sh
stx-count 12 scan/00012.bc probe.bc
opt -passes=instrprof -instrprof-atomic-counter-update-all probe.bc -o counted.bc
llc -O1 -filetype=obj counted.bc -o counted.o
```

Relink the observed program with the corresponding counted objects and `-fprofile-instr-generate`. Run a trusted workload with a fresh `LLVM_PROFILE_FILE` pattern ending in `-%p.profraw`. Use `llvm-profdata merge -sparse --text` to merge only that workload's raw files into one .txt result. Do not mix unrelated instrumentation. Keep this image out of performance comparisons. [The compiler procedure](clang-reproduction.md) automates the archive and driver steps for Clang.

Each defined function uses its original ordinal, including skipped definitions. Counters name the unit and function and use the original basic-block index as the slot. The command prints unit, definition, block and skipped counts. Blocks with no legal insertion point, naked functions and available-externally definitions can be missing. A block count charges the block as entered. Early exits that bypass later operations, including exceptional calls, can bias the resulting work estimate.

The current counter format carries a 56-bit input fingerprint in the profile hash field. The inspector compares this with the scanned input, rejects mixed revisions, duplicates, missing modules and unrecognized live block IDs, and refuses unversioned counts by default. The original controlled 891-unit observation used the earlier ordinal-only format in one isolated workspace. `--accept-unversioned` exists only for replay of such a matched capture. The tag cannot authenticate untrusted inputs or establish that a separately supplied facts file or saved flow was generated correctly.

## Three different kinds of evidence

**Closed calls.** A binding requires a direct compatible call to an available complete definition. An exact finite path may be supplied separately by the [path tools](dna.md). For a closed caller, the engine issues ordinary operations, contracts groups, and then reissues the windows surrounding the calls. It charges the child at each occurrence. The inspector subtracts those child terms when accumulating measured block counts. Every body goes through independent replay. In the records the positions in `order` refer back to original site IDs. An empty list means no change.

**Branches and recursion.** The ordinary scan prices blocks without choosing a favored path. It does not move code through a branch. It counts visits from the selected workload. A direct edge is attributed only when a target has one observed matching name and compatible counts. Obvious cross-unit internal names are excluded. If incoming counts would exceed a callee's entries, the inspector rejects those edges. Unmatched work remains in the exclusive totals. This attribution is evidence about a workload and may be ambiguous under aliases, weak definitions or dynamically selected targets.

The inspector collapses each strongly connected component of the measured graph. The component's entry count is total member entries minus internal calls. Compute its total as local exclusive prices plus each outgoing call count times the already computed mean cost of its child. Divide by entries to price one external visit. Components with no usable entry remain unattributed. For each sample the sum at the unassigned entry points must agree with the exclusive total within floating-point tolerance. Inclusive component totals overlap. Do not add them. Means cannot reconstruct which branch a particular caller took or the depth of a future recursive invocation.

**Repeated work.** For each sample, at least max(0, block visits − function entries) visits repeat work within an invocation. Apply this test separately per sample. A workload that never reached the loop cannot erase evidence from another. Skip unmeasured entries. Weight excess visits by the local pre-change price. The result is a lower bound on repetition under the entry-count assumptions. A necessary loop can score highly. Review its algorithm before proposing a change.

## What happened inside Clang 23.1.7

Both budgets used the same optimized Arm64 IR and the same eight observed workloads. The x86-64 column is a sensitivity check with a different resource budget. There was no native x86 Clang performance comparison in this experiment.

| Quantity | Arm64 | x86-64 |
|---|---:|---:|
| Static block bodies | 1,853,216 | 1,853,216 |
| Bodies with unknown terms | 836,090 | 836,090 |
| Time certificates | 864,055 | 879,953 |
| Joint time and pressure certificates | 428,729 | 430,229 |
| Distinct observed blocks | 125,480 | 125,480 |
| Dynamic block visits | 16,037,801,204 | 16,037,801,204 |
| Weighted known units before | 178,131,517,291 | 175,600,296,207 |
| Weighted known units after | 173,122,590,254 | 171,508,904,592 |
| Saved within windows | 4,889,625,734 | 4,011,707,278 |
| Saved by grouping | 55,642,600 | 39,517,730 |
| Saved by call placement | 63,658,703 | 40,166,607 |
| Modeled reduction | 2.81193% | 2.32995% |
| With optional guidance | 2.80697% | 2.33004% |

The 891 translation units contain 117,866 per-unit definitions and 11,736,409 original IR sites. Live-out markers increase the static tape count to 12,754,566. The exact graph has only 4,563 bound call sites. Most block bodies are isolated, 4,282 reach depth two and only two reach depth three. The observed graph is much deeper. Across the eight samples, 2,302,457,479 direct calls were attributed with another 108,004,393 missing or ambiguous. The component graphs reach depths of 41–46. All eight reconciled. Approximately 2.89 billion block visits retained an unknown term. The models price block boundaries in isolation, without branch probabilities or cross-block hardware overlap.

The feedback pass guided 1,837,092,214 call occurrences. Its effect was mixed, so it remains optional. The timings above represent hypothetical reordering under the stated machine rules. The [actual compiler refactor](clang-results.md) instead removes repeated work in two places where the rankings pointed.

For one ranked site, pass the exact IR symbol shown by the ranking. Use unit 963 only with a matching compilation database.

```sh
python3 -B bench/clang_finding.py results-arm 963 \
  _ZNK5clang17DiagnosticsEngine12DiagStateMap6lookupERNS_13SourceManagerENS_14SourceLocationE
```

The data are available for [Arm64](../evidence/recursive/arm64-base.json), [x86-64](../evidence/recursive/x86_64-base.json), [Arm64 feedback](../evidence/recursive/arm64-guided.json), [x86-64 feedback](../evidence/recursive/x86_64-guided.json) and repeated work under [both](../evidence/recursive/arm64-repeat.json) [budgets](../evidence/recursive/x86_64-repeat.json).
