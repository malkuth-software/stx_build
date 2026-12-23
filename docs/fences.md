# Which fence costs the most

A fence is a place that work may not cross. `stx-fences` reads one optimized module and its recorded block counts, releases one kind of fence, and prices each block under that release. It edits nothing.

## Two numbers that never mix

Releasing a fence does two things. It makes the same order cheaper on paper, because a wait is no longer charged. It also permits a better order. Only the second is a scheduling saving.

- **ACCOUNTING** is the incoming order under today's rule, less the incoming order under the release.
- **ORDERING** is the incoming order under the release, less the best order Priroda finds under the same release. Part of it is what today's best order already gives. The report prints that part and the rest.

## Releases

| Name | Released | Kind |
|---|---|---|
| `today` | Nothing. The published model's rules, with rule 2 for live values | |
| `today_peak_frozen` | Nothing. The peak may not rise at all, as in the published hierarchy | baseline check |
| `alias_proved` | Memory order between accesses that LLVM proves apart | proof |
| `alias_all_may` | Memory order between accesses not proved to overlap | ceiling |
| `calls_known`, `calls_unknown` | The drain at an ordinary call, by whether a lower cost for the callee is known | |
| `markers` | The drain and order at lifetime markers and assumptions, which emit no code | |
| `calls` | The last three | |
| `branches` | The block boundary along the most visited path | |
| `branches_every_exit` | The same, refusing any order that makes one exit later | |
| `branches_without_copies` | The same, stopping where another path joins | |
| `branches_valid_loads` | The same, with every load address assumed valid | ceiling |
| `registers` | The live value limit | ceiling |
| `alias_calls`, `alias_calls_branches` | The proved releases together | |
| `abc_registers`, `abc_all_may` | The line above plus one ceiling | ceiling |
| `everything`, `everything_valid_loads` | All of it | ceiling |

## Rules of the clock

The clock is the encoder's. Under today's rules every block's incoming price and best price are checked against the encoder. Every order is replayed against its graph, and every price against a lower bound no order can beat.

- **Memory.** An access waits for each earlier access it may conflict with. Two loads never conflict.
- **Calls.** A released call costs one tick plus the callee's lower cost, which is the cheapest path through its blocks. Later work waits while the callee needs the issue slots, then runs beside it. Calls keep their order and never overlap. Loads, stores and divisions keep their place unless alias analysis and the call's attributes allow a move. The callee's lower cost is subtracted again, since its blocks are counted on their own.
- **Branches.** A trace follows the most visited forward edge. Work rises above a branch only when LLVM says it is safe to run there. Nothing sinks below one. Later starts still wait for the branch. Each early exit is charged until its own work has finished, including the slots that hoisted work took. Where another path joins, the trace needs a copy of the block. A trace is credited only with visits that every profile with these counts must contain. Visits that joined later get their own trace from that point.
- **Always fixed.** Volatile and atomic accesses, inline assembly, and calls that may return twice or not at all.

An upper cost is known only when nothing inside is unbounded. The report says for how much of the work it is known, and for how much it is known only if loads take the modeled time.

## Run

Build with the installed Priroda libraries on `CMAKE_PREFIX_PATH`. Use the scan and profiles of the [workload study](recursive.md).

```sh
python3 tools/fences.py prepare OUT --scan SCAN --profiles PROFILES
python3 tools/fences.py bounds OUT --scan SCAN --jobs 2
python3 tools/fences.py run OUT --scan SCAN --jobs 2 --shard 0/8
python3 tools/fences.py report OUT
```

`bounds` runs three rounds, so a callee's cost reaches callers in other modules. A symbol with several definitions keeps the smallest lower cost. `run` keeps finished units and may be repeated or split into shards. `--yield-to NAME` stops the run when a process of that name appears. `report.txt` holds the tables and `ranked.json` the fences.

## The ranked fences

Each fence is released alone. Its value is the ordering saving that adds to today's. Savings overlap, so they do not sum to a release. `compiler` means LLVM's own analyses already permit it. `person` means only a source change can. The suggested change states what must be true first. `repeated_load` is different in kind: its value is the work of a load that would not run, and its basis column says `work`. A line of a merged instruction may be missing, and `near` marks a neighbour's line.

## Limits

The prices are ticks of a declared in-order budget, not time. A wide out-of-order core already finds some of this overlap. Registers a call would clobber are not charged. The code size of copied blocks is counted but not priced. The finder is not exhaustive, and the gap to the lower bound is reported.
