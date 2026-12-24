# Ordering stall by stall

The [planner](../include/stx_priroda/order.hpp) orders a whole window, of any length up to the encoder's limit, on the existing [Ready and Residency](ready.md) interfaces.

## Calling it

A caller describes its own graph: one row per instruction with its service and result bank, edges that hold a register or only order, live-in values with their arrival, and live-out values grouped by exit with the work that follows on that path. `Planner::order` returns the new order, or an empty one for unchanged, with the price before and after. The caller owns the planner and uses it for one window after another. It allocates only to exceed the largest window so far.

A row may be a gate, which nothing starts before, or a drain, which also waits for everything ahead of it. The caller's edges decide what may cross them. No exit may get later. An earlier exit counts as an improvement even if the finish is the same.

A caller may also link two sites that belong next to each other, first and then second, such as two accesses that LLVM clusters to become one paired access. After the search, every linked pair is brought together in the order returned wherever the edges allow it: the second moves up to the first, or the first down to the second, only past sites it neither reads nor is read by. This happens whether or not the search changed anything else, so a window may come back changed only to close its pairs. What a pair costs once adjacent is the caller's to price; `Ready::join` issues a site inside the instruction before it, taking no slot of its own. The audit counts the links given, those left apart and the windows changed only to close pairs.

The [tape version](../include/stx_priroda/stalls.hpp) describes each window between fences to the same planner.

## Bounds

A [Bound](../include/stx_priroda/bound.hpp) stores a lower cost and, if it is known, the distance to the upper one. An upper cost below the lower one cannot be written down. Five named operations compose bounds:

| Situation | Function | Lower | Upper |
|---|---|---|---|
| A drain between the pieces | `across_drain` | sum | sum |
| Pieces that may overlap | `overlapping` | longest dependent path, or the longer piece | sum |
| Work that waits for both | `wait_for_both` | larger | larger |
| Control that takes either | `either_path` | smaller | larger |
| A bounded number of visits | `repeat` | times the least | times the greatest |

One unknown upper cost makes the result's upper cost unknown. Overflow throws. `improves` is rules 1 and 2 of the project design. Registers inside the budget are free, per bank. On the line budgets (`arm64_line`, `x86_64_line`: one start in a tick) every value beyond the budget is charged as an eviction, a save and a reload: `charged` adds two ticks to the lower cost and six to the upper cost and to the finish under a stated long delay, for each such value. The times are then compared with that charge in them. Neither may rise, and if both upper costs are unknown, the finish under the stated long delay may not rise either. An order that fits is no better for fitting if it is later once the evictions it saves are paid for. With equal times a lower peak counts only if the other bank did not pay for it, so no two orders can each improve on the other.

The published budgets (`arm64`, `x86_64`) keep the reading of rule 2 that the evidence below was made under, so that it can be reproduced: an order that fits replaces one that does not, whatever their times, and if neither fits, no bank's excess may rise. The planner's `relief`, which lets a window finish later only to fit, applies to them alone.

## Blocks

A [block](../include/stx_priroda/blocks.hpp) is a contiguous strand of a base sequence. Each of its sites reads something the strand already made. It ends where the next site is unrelated, where a wait exceeds a stated patience, and always before a reader of an unbounded delay inside it. At most 64 sites and 16 inputs keep its summary a constant cost per site.

The summary holds a Bound, the registers it may need above those at entry, its net change, its ordered effects, and a max-plus matrix. A row is the first launch or one input's arrival. A column is the last launch, the last completion or one output's completion. The matrix is exact for the block run in isolation, and a test checks it against a slot-by-slot replay.

A block opens as a whole. Its registers are reserved until it closes. It then runs site by site, and every wait inside it is open to all other blocks. Opening uses the summary only.

## Storage

[Reserve](../src/reserve.hpp) keeps one promise: at any moment the open blocks can finish inside what they reserved, and the rest can then run in base order within the cap. A block opens only if that stays true. No choice leads into a corner, and nothing is undone. Two bases are tried: the incoming order, and a depth-first order that holds few values.

Work that opens storage waits until its slack is down to a lead time. The leads are none, the longest known service, and four times that.

## Search

A window that arrives within budget and at its lower bound on both clocks is left alone at once. The bound covers issue slots, each lane, dependent paths, late live-ins and the time of drains. For the common shape this is answered from the caller's spans in one walk back and one forward.

Otherwise up to six passes order single sites. If neither base sequence fits the budget, up to six more hold the excess to the lesser base or to the incoming order. A pass is skipped when it must repeat an earlier one.

From 150 sites on, up to four levels then cut the best order so far into strands and order those. When strands stop helping, one level cuts at each remaining wait. The limit is 25 passes. Each is linear in sites and edges, apart from a logarithm in one queue and in the storage ledger.

If something other than a drain follows the window, nothing beyond it may see a later date. This covers each value read there, memory, and the next free slot of each kind.

### Why 150

The strand level was compared with the same allowance of further passes by single sites, on seeds from 9,000,001 used for nothing else. The size chosen is the smallest measured one at which strands won on each machine alone, by a sign test at one in a hundred.

| Sites | Scenes per machine | Arm64 won, lost | x86-64 won, lost | Finish against single sites |
|---:|---:|---:|---:|---:|
| 30 | 1,200 | 0, 0 | 0, 0 | none |
| 60 | 1,200 | 0, 0 | 1, 1 | under 0.01% |
| 100 | 1,200 | 9, 1 | 7, 0 | 0.01% to 0.13% |
| 150 | 800 | 24, 4 | 21, 2 | 0.10% to 0.35% |
| 200 | 600 | 25, 10 | 9, 3 | 0.16% to 0.26% |
| 300 | 400 | 31, 17 | 10, 1 | 0.24% to 0.84% |
| 500 | 240 | 55, 34 | 10, 1 | 0.28% to 3.87% |
| 1,000 | 120 | 52, 28 | 6, 5 | 0.15% to 7.66% |

At 100 sites Arm64 narrowly misses the test. Strands win more often than they lose at every larger size, but x86-64 alone does not pass the test again at 200 or 1,000 sites, where there are fewer scenes. The case for strands is strong on Arm64 and weak on x86-64. Strands roughly double the time of the windows they are used on.

## Unknown delays

The long clock gives an unknown delay the most known work the integer registers could cover. A new order may not finish later on that clock. The delay counts against a reader as uncovered delay. It does not raise the priority of the work ahead of it: that opened storage early and lost time on both clocks.

## Why islands did not help

[Islands](../src/regions.cpp) also group dependent runs. Three things are lost there.

1. A group has one duration. A value made early and one made late become available together.
2. A group is an ordinary operation without a register bank. The order is chosen without storage, and the replay then refuses it.
3. The result is taken or refused for the whole body at once.

Over the runs below islands reordered 140,753 of 142,062 windows, and 1,021 of those orders were kept. A first version of blocks repeated part of the mistake. It launched each run as one indivisible node and never won a development scene, because an indivisible run leaves its own slots empty and cannot cross a point where the registers are full.

## In the hierarchy

`hierarchy::solve` takes a depth. The default is unchanged. `Depth::strands`, or `stx-hierarchy --strands`, adds this level after islands and before call moves. On the published budgets a body may then finish later than before if only that makes it fit the budget. On the line budgets the values that do not fit are charged in its time instead. Each record then carries a Bound for its callers.

## Study

Each [scene](../bench/stalls/scenes.cpp) is built around one dependent chain. Independent strands fill its waits and end in it, some values are shared, and the planted order stays within budget. The chain's length is a lower bound, and the encoder confirms that the planted order reaches it. `drift N` swaps legal neighbours at random, N sweeps over the scene, and never exceeds the register budget. `shuffle` is a random legal order, usually far over budget. The planted order is not shown to any method.

Numbers are total finish divided by the certified bound. *Site, repeated* gives the instruction level the same allowance of further levels that blocks get. Blocks are forced at every size here. Seeds start at 8,000,001 and were first used after rule 2 was settled. Times are wall time per site of the tape version with its full replays, on a shared host with a load of 15 to 17 on eight threads.

Windows of 10 to 100 sites, 1,000 scenes each

| Machine | Sites | Fill | Disorder | Scramble | Windows | Islands | Site | Site, repeated | Stall blocks | Blocks against repeated | At the bound, site and blocks | ns per site, site and blocks |
|---|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| arm64 | 10 | 60% | drift 64 | 1.120 | 1.061 | 1.058 | 1.002 | 1.002 | 1.002 | +0 -0 | 940, 940 | 3127, 1800 |
| arm64 | 10 | 60% | drift 8 | 1.101 | 1.049 | 1.046 | 1.002 | 1.002 | 1.002 | +0 -0 | 943, 943 | 2554, 2445 |
| arm64 | 10 | 95% | drift 64 | 1.122 | 1.055 | 1.052 | 1.003 | 1.003 | 1.003 | +0 -0 | 932, 932 | 5690, 4368 |
| arm64 | 10 | 95% | drift 8 | 1.111 | 1.048 | 1.045 | 1.003 | 1.003 | 1.003 | +0 -0 | 929, 929 | 2021, 1918 |
| arm64 | 30 | 60% | drift 64 | 1.224 | 1.148 | 1.144 | 1.002 | 1.002 | 1.002 | +0 -0 | 918, 918 | 3492, 2422 |
| arm64 | 30 | 60% | drift 8 | 1.120 | 1.082 | 1.080 | 1.002 | 1.002 | 1.002 | +0 -0 | 919, 919 | 3554, 3159 |
| arm64 | 30 | 95% | drift 64 | 1.194 | 1.127 | 1.123 | 1.002 | 1.002 | 1.002 | +0 -0 | 889, 889 | 4005, 3294 |
| arm64 | 30 | 95% | drift 8 | 1.090 | 1.043 | 1.041 | 1.002 | 1.002 | 1.002 | +0 -0 | 888, 888 | 4138, 3944 |
| arm64 | 100 | 60% | drift 64 | 1.370 | 1.169 | 1.168 | 1.002 | 1.002 | 1.002 | +6 -0 | 785, 798 | 3674, 4416 |
| arm64 | 100 | 60% | drift 8 | 1.173 | 1.111 | 1.110 | 1.002 | 1.002 | 1.002 | +8 -0 | 780, 791 | 5896, 8135 |
| arm64 | 100 | 95% | drift 64 | 1.441 | 1.220 | 1.216 | 1.004 | 1.004 | 1.003 | +14 -1 | 667, 684 | 3790, 5055 |
| arm64 | 100 | 95% | drift 8 | 1.177 | 1.137 | 1.135 | 1.004 | 1.003 | 1.003 | +9 -2 | 679, 690 | 6412, 8835 |
| x86_64 | 10 | 60% | drift 64 | 1.084 | 1.057 | 1.055 | 1.000 | 1.000 | 1.000 | +0 -0 | 1000, 1000 | 2864, 1993 |
| x86_64 | 10 | 60% | drift 8 | 1.068 | 1.040 | 1.039 | 1.000 | 1.000 | 1.000 | +0 -0 | 1000, 1000 | 2669, 1963 |
| x86_64 | 10 | 95% | drift 64 | 1.083 | 1.050 | 1.047 | 1.000 | 1.000 | 1.000 | +0 -0 | 1000, 1000 | 3408, 2443 |
| x86_64 | 10 | 95% | drift 8 | 1.068 | 1.037 | 1.034 | 1.000 | 1.000 | 1.000 | +0 -0 | 1000, 1000 | 2070, 2112 |
| x86_64 | 30 | 60% | drift 64 | 1.213 | 1.115 | 1.112 | 1.000 | 1.000 | 1.000 | +0 -0 | 996, 996 | 1858, 1322 |
| x86_64 | 30 | 60% | drift 8 | 1.085 | 1.017 | 1.016 | 1.000 | 1.000 | 1.000 | +0 -0 | 997, 997 | 3352, 2173 |
| x86_64 | 30 | 95% | drift 64 | 1.187 | 1.102 | 1.100 | 1.000 | 1.000 | 1.000 | +0 -0 | 995, 995 | 2407, 2227 |
| x86_64 | 30 | 95% | drift 8 | 1.076 | 1.014 | 1.013 | 1.000 | 1.000 | 1.000 | +0 -0 | 995, 995 | 2256, 1746 |
| x86_64 | 100 | 60% | drift 64 | 1.715 | 1.257 | 1.257 | 1.009 | 1.008 | 1.008 | +9 -0 | 768, 781 | 3746, 4947 |
| x86_64 | 100 | 60% | drift 8 | 1.264 | 1.146 | 1.146 | 1.005 | 1.005 | 1.005 | +3 -0 | 816, 820 | 3878, 5002 |
| x86_64 | 100 | 95% | drift 64 | 1.740 | 1.289 | 1.289 | 1.017 | 1.016 | 1.015 | +10 -4 | 584, 600 | 4875, 6665 |
| x86_64 | 100 | 95% | drift 8 | 1.275 | 1.166 | 1.166 | 1.012 | 1.011 | 1.011 | +10 -1 | 616, 631 | 4159, 6280 |

Larger windows, 100 scenes each (300 of 300 sites, 30 of 3,000)

| Machine | Sites | Fill | Disorder | Scramble | Windows | Islands | Site | Site, repeated | Stall blocks | Blocks against repeated | At the bound, site and blocks | ns per site, site and blocks |
|---|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| arm64 | 300 | 80% | drift 64 | 1.646 | 1.306 | 1.306 | 1.035 | 1.026 | 1.025 | +24 -19 | 7, 12 | 6215, 12216 |
| arm64 | 1000 | 60% | drift 512 | 1.771 | 1.353 | 1.353 | 1.106 | 1.081 | 1.057 | +45 -17 | 0, 0 | 9398, 22841 |
| arm64 | 1000 | 60% | drift 64 | 1.609 | 1.271 | 1.271 | 1.094 | 1.065 | 1.043 | +49 -19 | 0, 0 | 8432, 20457 |
| arm64 | 1000 | 60% | drift 8 | 1.256 | 1.188 | 1.188 | 1.082 | 1.063 | 1.054 | +39 -13 | 0, 0 | 12026, 25615 |
| arm64 | 1000 | 80% | drift 512 | 2.050 | 1.509 | 1.509 | 1.251 | 1.175 | 1.132 | +59 -17 | 0, 0 | 9175, 24395 |
| arm64 | 1000 | 80% | drift 64 | 1.796 | 1.389 | 1.389 | 1.236 | 1.177 | 1.150 | +50 -23 | 0, 0 | 9063, 22505 |
| arm64 | 1000 | 80% | drift 8 | 1.297 | 1.249 | 1.249 | 1.161 | 1.135 | 1.125 | +42 -13 | 0, 0 | 9777, 21868 |
| arm64 | 1000 | 95% | drift 512 | 2.249 | 1.624 | 1.624 | 1.303 | 1.224 | 1.180 | +65 -19 | 0, 0 | 10031, 28513 |
| arm64 | 1000 | 95% | drift 64 | 1.903 | 1.463 | 1.463 | 1.299 | 1.225 | 1.169 | +68 -19 | 0, 0 | 7840, 22434 |
| arm64 | 1000 | 95% | drift 8 | 1.334 | 1.316 | 1.316 | 1.215 | 1.190 | 1.179 | +28 -15 | 0, 0 | 9579, 21727 |
| arm64 | 3000 | 80% | drift 64 | 1.849 | 1.410 | 1.410 | 1.379 | 1.247 | 1.171 | +28 -1 | 0, 0 | 6990, 22225 |
| x86_64 | 300 | 80% | drift 64 | 2.204 | 1.479 | 1.479 | 1.058 | 1.052 | 1.051 | +13 -2 | 13, 14 | 6930, 14298 |
| x86_64 | 1000 | 60% | drift 512 | 2.741 | 1.767 | 1.767 | 1.091 | 1.082 | 1.081 | +15 -8 | 0, 0 | 6714, 17508 |
| x86_64 | 1000 | 60% | drift 64 | 2.319 | 1.529 | 1.529 | 1.037 | 1.032 | 1.030 | +15 -3 | 0, 0 | 5470, 14544 |
| x86_64 | 1000 | 60% | drift 8 | 1.476 | 1.274 | 1.274 | 1.021 | 1.020 | 1.018 | +8 -1 | 0, 0 | 6306, 14968 |
| x86_64 | 1000 | 80% | drift 512 | 2.974 | 1.829 | 1.829 | 1.118 | 1.113 | 1.113 | +7 -3 | 0, 0 | 5660, 15443 |
| x86_64 | 1000 | 80% | drift 64 | 2.485 | 1.543 | 1.543 | 1.049 | 1.047 | 1.045 | +10 -4 | 0, 0 | 5796, 15464 |
| x86_64 | 1000 | 80% | drift 8 | 1.534 | 1.268 | 1.268 | 1.026 | 1.026 | 1.025 | +5 -2 | 0, 0 | 5151, 12871 |
| x86_64 | 1000 | 95% | drift 512 | 3.030 | 1.856 | 1.856 | 1.129 | 1.122 | 1.119 | +8 -0 | 0, 0 | 5134, 13498 |
| x86_64 | 1000 | 95% | drift 64 | 2.533 | 1.556 | 1.556 | 1.061 | 1.058 | 1.056 | +10 -2 | 0, 0 | 4942, 13404 |
| x86_64 | 1000 | 95% | drift 8 | 1.551 | 1.259 | 1.259 | 1.035 | 1.033 | 1.031 | +4 -3 | 0, 0 | 5748, 14380 |
| x86_64 | 3000 | 80% | drift 64 | 2.598 | 1.577 | 1.577 | 1.049 | 1.047 | 1.045 | +4 -0 | 0, 0 | 5542, 16785 |

Scenes that arrive far over the budget (full shuffles, 100 each). Fitting orders, and their finish:

| Machine | Fill | Islands fit | Site fits | Repeated fits | Blocks fit | Site | Site, repeated | Stall blocks |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| arm64 | 60% | 0 | 64 | 64 | 64 | 1.158 | 1.147 | 1.103 |
| arm64 | 80% | 0 | 52 | 52 | 52 | 1.323 | 1.306 | 1.248 |
| arm64 | 95% | 0 | 47 | 47 | 47 | 1.632 | 1.611 | 1.464 |
| x86_64 | 60% | 0 | 16 | 16 | 16 | 2.338 | 2.321 | 2.145 |
| x86_64 | 80% | 0 | 11 | 11 | 11 | 2.770 | 2.757 | 2.470 |
| x86_64 | 95% | 0 | 13 | 13 | 13 | 2.498 | 2.483 | 2.244 |

Islands: 142,062 windows proposed, 140,753 reordered, 1,021 kept.

| Machine | Disorder | Unknown loads | Delays | Scramble | Islands | Site | Stall blocks | Blocks, not told |
|---|---|---:|---|---:|---:|---:|---:|---:|
| arm64 | drift 512 | 10% | short | 135060 | 99419 | 84487 | 77630 | 74555 |
| arm64 | drift 512 | 10% | half long | 251171 | 218200 | 201638 | 191288 | 196583 |
| arm64 | drift 512 | 10% | long | 341715 | 301597 | 279064 | 258099 | 280313 |
| arm64 | drift 512 | 30% | short | 135060 | 99419 | 84957 | 78070 | 74555 |
| arm64 | drift 512 | 30% | half long | 418641 | 371077 | 356726 | 337458 | 348638 |
| arm64 | drift 512 | 30% | long | 608370 | 527106 | 491326 | 458557 | 487609 |
| arm64 | drift 64 | 10% | short | 118319 | 91505 | 83908 | 79118 | 75747 |
| arm64 | drift 64 | 10% | half long | 233208 | 208599 | 198331 | 191346 | 199971 |
| arm64 | drift 64 | 10% | long | 317499 | 290745 | 272966 | 261016 | 281579 |
| arm64 | drift 64 | 30% | short | 118319 | 91505 | 85229 | 81484 | 75747 |
| arm64 | drift 64 | 30% | half long | 385860 | 356378 | 345579 | 337475 | 350321 |
| arm64 | drift 64 | 30% | long | 551207 | 500955 | 477144 | 456113 | 489836 |
| arm64 | shuffle 0 | 10% | short | 141430 | 141430 | 82925 | 80049 | 83818 |
| arm64 | shuffle 0 | 10% | half long | 224863 | 224863 | 199581 | 190249 | 208925 |
| arm64 | shuffle 0 | 10% | long | 293433 | 293433 | 276362 | 259880 | 296398 |
| arm64 | shuffle 0 | 30% | short | 141430 | 141430 | 80636 | 78442 | 83818 |
| arm64 | shuffle 0 | 30% | half long | 355409 | 355409 | 349573 | 333527 | 368687 |
| arm64 | shuffle 0 | 30% | long | 512387 | 512387 | 487276 | 448397 | 523357 |
| x86_64 | drift 512 | 10% | short | 140937 | 86677 | 53088 | 52866 | 52723 |
| x86_64 | drift 512 | 10% | half long | 271200 | 216387 | 177796 | 177420 | 179734 |
| x86_64 | drift 512 | 10% | long | 375197 | 308293 | 257415 | 255545 | 261570 |
| x86_64 | drift 512 | 30% | short | 140937 | 86677 | 53131 | 52957 | 52723 |
| x86_64 | drift 512 | 30% | half long | 472754 | 390968 | 326469 | 324549 | 328663 |
| x86_64 | drift 512 | 30% | long | 698063 | 551932 | 433929 | 431300 | 439679 |
| x86_64 | drift 64 | 10% | short | 117769 | 73145 | 49891 | 49768 | 49506 |
| x86_64 | drift 64 | 10% | half long | 245932 | 198451 | 174152 | 174056 | 174186 |
| x86_64 | drift 64 | 10% | long | 341438 | 284208 | 251216 | 250047 | 254991 |
| x86_64 | drift 64 | 30% | short | 117769 | 73145 | 49814 | 49737 | 49506 |
| x86_64 | drift 64 | 30% | half long | 432379 | 358763 | 317628 | 317158 | 321302 |
| x86_64 | drift 64 | 30% | long | 624326 | 498897 | 421515 | 419812 | 427016 |
| x86_64 | shuffle 0 | 10% | short | 124051 | 124051 | 64783 | 61884 | 76888 |
| x86_64 | shuffle 0 | 10% | half long | 217646 | 217646 | 186906 | 177520 | 201781 |
| x86_64 | shuffle 0 | 10% | long | 287072 | 287072 | 266627 | 247577 | 289657 |
| x86_64 | shuffle 0 | 30% | short | 124051 | 124051 | 63806 | 61540 | 76888 |
| x86_64 | shuffle 0 | 30% | half long | 359610 | 359610 | 339297 | 320575 | 372729 |
| x86_64 | shuffle 0 | 30% | long | 524266 | 524266 | 462992 | 431524 | 521265 |

*Not told* means the order was made without knowing which loads are unbounded. A long delay adds 100 ticks. The [earlier run](../evidence/stalls/held-out) used seeds from 7,000,001 and the older reading of rule 2, under which a peak could not rise at all.

## Time

Processor time per site for the planner alone, on a caller's graph. Seven windows in eight arrive at their bound and the eighth has drifted. The *before* column is the tape version as it stood before this work, on the same windows and in the same minute. It includes the encoding and replay that a caller's graph does not need. Load was 15 to 16 on eight threads.

| Machine | Sites | Before, mix | Mix | At the bound | Drifted |
|---|---:|---:|---:|---:|---:|
| arm64 | 3 | 901 ns | 48 ns | 35 ns | 141 ns |
| arm64 | 10 | 786 ns | 112 ns | 30 ns | 687 ns |
| arm64 | 30 | 721 ns | 154 ns | 39 ns | 965 ns |
| arm64 | 100 | 834 ns | 328 ns | 37 ns | 2,362 ns |
| x86_64 | 3 | 848 ns | 40 ns | 34 ns | 89 ns |
| x86_64 | 10 | 705 ns | 61 ns | 27 ns | 295 ns |
| x86_64 | 30 | 685 ns | 120 ns | 33 ns | 728 ns |
| x86_64 | 100 | 783 ns | 277 ns | 36 ns | 1,967 ns |

## Misses

- Below 100 sites blocks change nothing. The gain there is from ordering the whole window within storage, by single sites.
- Above that, blocks lose to the repeated instruction level in some scenes, as the tables count.
- Full shuffles stay far from the bound, on x86-64 above all, where only 11 to 16 scenes in 100 can be brought within budget.
- A window at its bound is not searched for fewer registers or an earlier inner exit.
- Strands are not used in a window with a gate or a drain inside.
- Being told about unknown loads costs time when they turn out short.

## Reproduce

```sh
build/stalls-check summaries
build/stalls-check levels
build/stalls-check arm64
build/stalls-check x86_64
build/order-check
build/priroda-windows digest 20000001 7000
build/priroda-windows time arm64 10 20000001 2000 15
bench/stalls/sweep.sh build/priroda-stalls OUT 3
python3 -B bench/stalls/table.py OUT
```

A model result is not a measurement on hardware.
