# Clang as the workload

We used the unmodified LLVM project 23.1.7 Clang frontend and driver sources from a release build on a shared Apple M4 worker. Clang and libc++ were 23.1.7. The analyzer replayed 891 C++ translation units with optimized LLVM bitcode, line tables and time tracing. Its diagnostic replay removes precompiled-header and plug-in arguments from the measured commands. Four translation units yielded no definitions. Input extraction and compiler execution precede the price-engine measurements.

## Data and coverage

The corpus contains 11,736,409 optimized IR sites, 117,866 definitions counted per unit and 1,853,216 basic blocks. The [inspector](https://github.com/malkuth-software/stx_analysis) preserves a marker for values leaving a block, adding 1,018,157 zero-charge events. Multiple blocks of a function are alternative or repeated control flow. They are not concatenated and their costs are not summed into a program duration.

Each translation unit owns a dictionary of 4,096 direct-address slots. Equality checks include banks, operation classes, charges, ordered dependencies and outputs. A collision can cost a fresh encoding. Sharing never coalesces the functions themselves or their invocation counts. Equality is of modeled structure, not source behavior. The same IR was priced using each of the two fixed contracts on the same M4.

| Quantity | Arm64 | x86-64 |
|---|---:|---:|
| Geometry records encoded | 407,178 | 407,176 |
| Exact dictionary reuses | 1,446,038 | 1,446,040 |
| Packed bytes across 891 independent images | 105,256,311 | 105,489,094 |
| Median read and index time | 2.084 s | 2.093 s |
| Median pack time | 0.299 s | 0.294 s |
| Median reopen time from bytes | 0.559 s | 0.563 s |

The three runs per contract alternated by architecture. [Raw totals and counters](../evidence/m4/clang.json) include every run. Read and index includes parsing the prepared exchange file. Reopening restores the table and its pressure index from the packed bytes. These timings exclude LLVM extraction, recompilation and the differential replays. The images were processed one module at a time.

## What moving a call means

Of 1,401,356 anchor events, only 4,563 had directly reusable prices from a known single-block body in that module. The rest include external calls, effects and calls to functions with multiple possible paths. They retain an explicit unknown component. No movement can use a guessed body price to claim a saving.

A strict initial study of independently movable single-block callees found 227 eligible call sites and no alternate gaps. The useful extension is to preserve effect order and the same invocation. Its internal price then cancels. In this mode an ordered or external call may only cross independent arithmetic within its block, subject to the model restrictions. There were 66,954 sites with a different possible position. Test the first and last allowed gaps, omitting no-ops. For every such query the benchmark physically shifted the event in a fresh tape, remapped SSA IDs, rebuilt the affected block and compared the finish and all three pressure peaks to the reopened cache.

| Price relative to the baseline | Arm64 | x86-64 |
|---|---:|---:|
| Lower | 32,686 | 36,157 |
| Equal | 29,684 | 25,859 |
| Higher | 7,187 | 7,541 |
| Checked | 69,557 | 69,557 |

These are endpoint comparisons under fixed assumptions. They do not imply that any source edit is legal, or that any given block executes often. Profile meaningful cases and verify the changed decomposition.

## Hot queries

The [even sample](../evidence/m4/arm64-even.json) takes 16 units at equal intervals in compile database order. The [detail sample](../evidence/m4/arm64-detail.json) covers the interpreter, semantic expression handling and AST writing. For each, first check every distinct move against a separate forward accounting routine. Then generate a fixed stream of 100,000 requests with replacement. Warm once, run ten measured rounds and alternate query and replay order. No file parsing, compiler startup, request generation, rendering or pressure query is in the timing interval. The comparator replays the local block with preallocated scratch and does not construct a replacement index.

| Contract and set | Distinct moves | Cached mean ns at median batch | Forward replay ns | Ratio of medians |
|---|---:|---:|---:|---:|
| [Arm64 even](../evidence/m4/arm64-even.csv) | 685 | 9.42 | 131.58 | 13.97× |
| [Arm64 detail](../evidence/m4/arm64-detail.csv) | 4,622 | 19.17 | 181.59 | 9.47× |
| [x86-64 even](../evidence/m4/x86_64-even.csv) | 685 | 9.85 | 132.99 | 13.51× |
| [x86-64 detail](../evidence/m4/x86_64-detail.csv) | 4,622 | 35.36 | 164.43 | 4.65× |

Scheduling on the shared worker caused variation, visible in the raw batches. These are amortized query costs. They are not single-query tail latencies, physical x86 measurements, or improvements to compiler speed.

## Identical x86-64 images on a second host

The same 19 x86-64 model images were transferred without recompiling the inputs. A separate Linux x86-64 build of the query engine used Clang 21.1.8 on an Intel Core i7-1165G7. The number of distinct moves, sum of block sizes and result checksum match the corresponding M4 runs on every batch. The model still consumes the original M4-produced IR. This isolates the host running the price engine. It does not test x86-specific lowering of Clang itself.

| Sample | Distinct moves | Median batch mean ns per query | Forward replay ns | Ratio of medians | Result checksum |
|---|---:|---:|---:|---:|---:|
| [Even](../evidence/linux/even.csv) | 685 | 12.28 | 156.70 | 12.76× | 2,681,933 |
| [Detail](../evidence/linux/detail.csv) | 4,622 | 19.26 | 211.47 | 10.98× | 4,098,604 |

Rebuild `priroda-queries` with the release option. Supply the same saved images as positional arguments, in the order of the corresponding [even](../evidence/m4/x86_64-even.json) or [detail](../evidence/m4/x86_64-detail.json) sample. The benchmark checks all distinct moves and uses the same deterministic request stream in both processes.

## Pressure and scale

A separate [paired control](../evidence/m4/pressure.json) replaces only the range-maximum implementation. The generated stream has a movable call every 64 positions. Each measured round uses 100,000 requests, with seven batches per run. On 1,048,576 operations the tree took 235.3 and 242.3 ns for register peaks. The blocked maximum table took 97.8 and 97.5 ns. The four runs used A B B A order and matching result checksums. The full pressure check is deliberately separate from a time-only query.

## Reproduce

On a designated worker build both repositories. Use the inspector to create a scan with bitcode retained. The scan directory must contain only the desired population, an index.ndjson file and the corresponding bitcode paths.

```sh
python3 -B bench/study.py /path/to/clang-scan out/study \
  --flow /path/to/stx-flow --build build --jobs 2
python3 -B bench/compare_pressure.py out/ranges --cxx clang++
```

Pass fresh output paths. Raw exchange files and names can contain private information. The published evidence contains only reviewed observations.
