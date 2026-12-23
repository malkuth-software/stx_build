# Ordering stall by stall

The [stall level](../include/stx_priroda/stalls.hpp) orders a whole window, of any length up to the encoder's limit, on the existing [Ready and Residency](ready.md) interfaces. A window ends at a drain, a branch or a marker.

## Bounds

A [Bound](../include/stx_priroda/bound.hpp) stores a lower cost and, if it is known, the distance to the upper one. An upper cost below the lower one cannot be written down. Five named operations compose bounds:

| Situation | Function | Lower | Upper |
|---|---|---|---|
| A drain between the pieces | `across_drain` | sum | sum |
| Pieces that may overlap | `overlapping` | longest dependent path, or the longer piece | sum |
| Work that waits for both | `wait_for_both` | larger | larger |
| Control that takes either | `either_path` | smaller | larger |
| A bounded number of visits | `repeat` | times the least | times the greatest |

One unknown upper cost makes the result's upper cost unknown. Overflow throws. `improves` is rules 1 and 2 of the project design, read strictly: a peak may exceed neither the budget nor its earlier value.

## Blocks

A [block](../include/stx_priroda/blocks.hpp) is a contiguous strand of a base sequence. Each of its sites reads something the strand already made. It ends where the next site is unrelated, where a wait exceeds a stated patience, and always before a reader of an unbounded delay inside it. At most 64 sites and 16 inputs keep its summary a constant cost per site.

The summary holds a Bound, the registers it may need above those at entry, its net change, its ordered effects, and a max-plus matrix. A row is the first launch or one input's arrival. A column is the last launch, the last completion or one output's completion. The matrix is exact for the block run in isolation, and a test checks it against a slot-by-slot replay.

A block opens as a whole. Its registers are reserved until it closes. It then runs site by site, and every wait inside it is open to all other blocks. Opening uses the summary only.

## Storage

[Reserve](../src/reserve.hpp) keeps one promise: at any moment the open blocks can finish inside what they reserved, and the rest can then run in base order within the cap. A block opens only if that stays true. No choice leads into a corner, and nothing is undone. Two bases are tried: the incoming order, and a depth-first order that holds few values.

Work that opens storage waits until its slack is down to a lead time. The leads are none, the longest known service, and four times that.

## Search

One walk prices the incoming order. Six passes order single sites. Up to four levels then cut the best order so far into strands and order those. When strands stop helping, one level cuts at each remaining wait. The limit is 19 passes. A window stops early once it reaches the clock's own lower bound within budget. Each pass is linear in sites and edges, apart from a logarithm in one queue and in the storage ledger.

If a branch or marker ends the window, nothing beyond it may see a later date. This covers each value read there, memory, and the next free slot of each kind.

## Unknown delays

The long clock gives an unknown delay the most known work the integer registers could cover. A new order may not finish later on that clock. The delay counts against a reader as uncovered delay. It does not raise the priority of the work ahead of it: that opened storage early and lost time on both clocks.

## Why islands did not help

[Islands](../src/regions.cpp) also group dependent runs. Three things are lost there.

1. A group has one duration. A value made early and one made late become available together.
2. A group is an ordinary operation without a register bank. The order is chosen without storage, and the replay then refuses it.
3. The result is taken or refused for the whole body at once.

Over the runs below islands reordered 141,223 of 142,504 windows, and 919 of those orders were kept. A first version of blocks repeated part of the mistake. It launched each run as one indivisible node and never won a development scene, because an indivisible run leaves its own slots empty and cannot cross a point where the registers are full.

## In the hierarchy

`hierarchy::solve` takes a depth. The default is unchanged. `Depth::strands`, or `stx-hierarchy --strands`, adds this level after islands and before call moves. Each record then carries a Bound for its callers.

## Study

Each [scene](../bench/stalls/scenes.cpp) is built around one dependent chain. Independent strands fill its waits and end in it, some values are shared, and the planted order stays within budget. The chain's length is a lower bound, and the encoder confirms that the planted order reaches it. `drift N` swaps legal neighbours at random, N sweeps over the scene, and never exceeds the register budget. `shuffle` is a random legal order, usually far over budget. The planted order is not shown to any method.

Numbers are total finish divided by the certified bound. *Site, repeated* gives the instruction level the same allowance of further levels that blocks get. Development used seeds below 2,000. These start at 7,000,001. Times are from a shared host with a load of 15 to 19 on eight threads.

Windows of 10 to 100 sites, 1,000 scenes each

| Machine | Sites | Fill | Disorder | Scramble | Windows | Islands | Site | Site, repeated | Stall blocks | Blocks against repeated | At the bound, site and blocks | ns per site, site and blocks |
|---|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| arm64 | 10 | 60% | drift 64 | 1.110 | 1.055 | 1.053 | 1.016 | 1.016 | 1.016 | +0 -0 | 866, 866 | 6478, 3493 |
| arm64 | 10 | 60% | drift 8 | 1.097 | 1.041 | 1.037 | 1.013 | 1.013 | 1.013 | +0 -0 | 887, 887 | 2590, 2521 |
| arm64 | 10 | 95% | drift 64 | 1.116 | 1.051 | 1.048 | 1.017 | 1.017 | 1.017 | +0 -0 | 853, 853 | 4236, 3717 |
| arm64 | 10 | 95% | drift 8 | 1.105 | 1.042 | 1.040 | 1.017 | 1.017 | 1.017 | +0 -0 | 864, 864 | 4841, 2470 |
| arm64 | 30 | 60% | drift 64 | 1.230 | 1.161 | 1.153 | 1.003 | 1.003 | 1.003 | +0 -0 | 902, 902 | 3732, 3313 |
| arm64 | 30 | 60% | drift 8 | 1.124 | 1.087 | 1.084 | 1.002 | 1.002 | 1.002 | +0 -0 | 911, 911 | 3859, 2995 |
| arm64 | 30 | 95% | drift 64 | 1.199 | 1.129 | 1.123 | 1.003 | 1.003 | 1.003 | +0 -0 | 887, 887 | 4326, 4643 |
| arm64 | 30 | 95% | drift 8 | 1.093 | 1.050 | 1.048 | 1.002 | 1.002 | 1.002 | +0 -0 | 897, 897 | 3134, 2525 |
| arm64 | 100 | 60% | drift 64 | 1.368 | 1.175 | 1.174 | 1.002 | 1.002 | 1.002 | +13 -2 | 792, 809 | 4803, 5803 |
| arm64 | 100 | 60% | drift 8 | 1.171 | 1.111 | 1.110 | 1.002 | 1.002 | 1.001 | +8 -0 | 815, 828 | 4553, 5403 |
| arm64 | 100 | 95% | drift 64 | 1.435 | 1.209 | 1.206 | 1.004 | 1.004 | 1.003 | +11 -2 | 675, 692 | 5515, 6942 |
| arm64 | 100 | 95% | drift 8 | 1.173 | 1.133 | 1.131 | 1.004 | 1.004 | 1.004 | +5 -3 | 674, 682 | 4747, 6343 |
| x86_64 | 10 | 60% | drift 64 | 1.090 | 1.057 | 1.055 | 1.015 | 1.015 | 1.015 | +0 -0 | 911, 911 | 4687, 4120 |
| x86_64 | 10 | 60% | drift 8 | 1.076 | 1.046 | 1.045 | 1.013 | 1.013 | 1.013 | +0 -0 | 924, 924 | 3946, 4578 |
| x86_64 | 10 | 95% | drift 64 | 1.082 | 1.051 | 1.049 | 1.016 | 1.016 | 1.016 | +0 -0 | 909, 909 | 4391, 3395 |
| x86_64 | 10 | 95% | drift 8 | 1.069 | 1.041 | 1.039 | 1.010 | 1.010 | 1.010 | +0 -0 | 938, 938 | 2746, 4309 |
| x86_64 | 30 | 60% | drift 64 | 1.220 | 1.119 | 1.115 | 1.002 | 1.002 | 1.002 | +0 -1 | 969, 969 | 4363, 3561 |
| x86_64 | 30 | 60% | drift 8 | 1.083 | 1.014 | 1.014 | 1.000 | 1.000 | 1.000 | +0 -0 | 996, 996 | 5260, 3735 |
| x86_64 | 30 | 95% | drift 64 | 1.180 | 1.098 | 1.095 | 1.001 | 1.001 | 1.001 | +0 -0 | 981, 981 | 5482, 5549 |
| x86_64 | 30 | 95% | drift 8 | 1.072 | 1.014 | 1.013 | 1.000 | 1.000 | 1.000 | +0 -0 | 997, 997 | 3077, 3822 |
| x86_64 | 100 | 60% | drift 64 | 1.715 | 1.268 | 1.268 | 1.009 | 1.008 | 1.008 | +6 -0 | 756, 772 | 4907, 6432 |
| x86_64 | 100 | 60% | drift 8 | 1.257 | 1.145 | 1.145 | 1.005 | 1.005 | 1.005 | +3 -0 | 820, 831 | 4845, 5696 |
| x86_64 | 100 | 95% | drift 64 | 1.753 | 1.293 | 1.293 | 1.016 | 1.016 | 1.015 | +8 -2 | 554, 569 | 7261, 10297 |
| x86_64 | 100 | 95% | drift 8 | 1.277 | 1.167 | 1.167 | 1.011 | 1.011 | 1.011 | +7 -0 | 609, 614 | 7988, 10289 |

Larger windows, 100 scenes each (300 of 300 sites, 30 of 3,000)

| Machine | Sites | Fill | Disorder | Scramble | Windows | Islands | Site | Site, repeated | Stall blocks | Blocks against repeated | At the bound, site and blocks | ns per site, site and blocks |
|---|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| arm64 | 300 | 80% | drift 64 | 1.650 | 1.307 | 1.307 | 1.031 | 1.023 | 1.021 | +31 -14 | 5, 9 | 8501, 16116 |
| arm64 | 1000 | 60% | drift 512 | 1.750 | 1.344 | 1.344 | 1.087 | 1.056 | 1.047 | +46 -17 | 0, 0 | 10021, 23259 |
| arm64 | 1000 | 60% | drift 64 | 1.598 | 1.267 | 1.267 | 1.079 | 1.051 | 1.046 | +41 -17 | 0, 0 | 9406, 20520 |
| arm64 | 1000 | 60% | drift 8 | 1.251 | 1.186 | 1.186 | 1.063 | 1.048 | 1.043 | +40 -17 | 0, 0 | 9058, 19611 |
| arm64 | 1000 | 60% | shuffle 0 | 1.908 | 1.908 | 1.908 | 1.405 | 1.399 | 1.376 | +41 -6 | 0, 0 | 4651, 13195 |
| arm64 | 1000 | 80% | drift 512 | 2.054 | 1.511 | 1.511 | 1.249 | 1.172 | 1.129 | +62 -22 | 0, 0 | 8562, 21956 |
| arm64 | 1000 | 80% | drift 64 | 1.793 | 1.380 | 1.380 | 1.220 | 1.155 | 1.126 | +54 -20 | 0, 0 | 9672, 25350 |
| arm64 | 1000 | 80% | drift 8 | 1.304 | 1.255 | 1.255 | 1.171 | 1.145 | 1.139 | +30 -22 | 0, 0 | 8260, 17836 |
| arm64 | 1000 | 80% | shuffle 0 | 2.155 | 2.155 | 2.155 | 1.746 | 1.736 | 1.709 | +32 -6 | 0, 0 | 3477, 9357 |
| arm64 | 1000 | 95% | drift 512 | 2.247 | 1.642 | 1.642 | 1.317 | 1.220 | 1.173 | +63 -18 | 0, 0 | 7342, 20007 |
| arm64 | 1000 | 95% | drift 64 | 1.919 | 1.467 | 1.467 | 1.288 | 1.230 | 1.178 | +59 -18 | 0, 0 | 7847, 21244 |
| arm64 | 1000 | 95% | drift 8 | 1.343 | 1.316 | 1.316 | 1.216 | 1.192 | 1.180 | +38 -14 | 0, 0 | 8527, 17851 |
| arm64 | 1000 | 95% | shuffle 0 | 2.309 | 2.309 | 2.309 | 2.003 | 1.997 | 1.973 | +24 -5 | 0, 0 | 3391, 7563 |
| arm64 | 3000 | 80% | drift 64 | 1.839 | 1.409 | 1.409 | 1.355 | 1.244 | 1.157 | +28 -1 | 0, 0 | 6788, 21777 |
| x86_64 | 300 | 80% | drift 64 | 2.206 | 1.477 | 1.477 | 1.065 | 1.059 | 1.056 | +20 -2 | 7, 7 | 10261, 20658 |
| x86_64 | 1000 | 60% | drift 512 | 2.758 | 1.783 | 1.783 | 1.082 | 1.078 | 1.076 | +9 -5 | 0, 0 | 6187, 15788 |
| x86_64 | 1000 | 60% | drift 64 | 2.347 | 1.527 | 1.527 | 1.030 | 1.028 | 1.027 | +7 -2 | 1, 1 | 6411, 15629 |
| x86_64 | 1000 | 60% | drift 8 | 1.483 | 1.277 | 1.277 | 1.016 | 1.016 | 1.015 | +4 -0 | 2, 2 | 5795, 13660 |
| x86_64 | 1000 | 60% | shuffle 0 | 2.439 | 2.439 | 2.439 | 2.404 | 2.404 | 2.393 | +6 -0 | 0, 0 | 1955, 2854 |
| x86_64 | 1000 | 80% | drift 512 | 2.961 | 1.844 | 1.844 | 1.123 | 1.118 | 1.116 | +11 -4 | 0, 0 | 6164, 16673 |
| x86_64 | 1000 | 80% | drift 64 | 2.489 | 1.550 | 1.550 | 1.051 | 1.049 | 1.047 | +8 -2 | 0, 0 | 6777, 16864 |
| x86_64 | 1000 | 80% | drift 8 | 1.537 | 1.274 | 1.274 | 1.030 | 1.028 | 1.028 | +5 -2 | 1, 1 | 6835, 16186 |
| x86_64 | 1000 | 80% | shuffle 0 | 2.615 | 2.615 | 2.615 | 2.554 | 2.552 | 2.540 | +9 -0 | 0, 0 | 2464, 3769 |
| x86_64 | 1000 | 95% | drift 512 | 3.048 | 1.874 | 1.874 | 1.137 | 1.132 | 1.128 | +15 -7 | 0, 0 | 7224, 18677 |
| x86_64 | 1000 | 95% | drift 64 | 2.525 | 1.553 | 1.553 | 1.063 | 1.059 | 1.057 | +7 -1 | 0, 0 | 5789, 14533 |
| x86_64 | 1000 | 95% | drift 8 | 1.560 | 1.274 | 1.274 | 1.038 | 1.035 | 1.032 | +8 -1 | 0, 0 | 5177, 12492 |
| x86_64 | 1000 | 95% | shuffle 0 | 2.701 | 2.701 | 2.701 | 2.644 | 2.642 | 2.624 | +10 -1 | 0, 0 | 3452, 5477 |
| x86_64 | 3000 | 80% | drift 64 | 2.581 | 1.554 | 1.554 | 1.052 | 1.048 | 1.047 | +5 -3 | 0, 0 | 6989, 19684 |

Islands: 142,504 windows proposed, 141,223 reordered, 919 kept.

| Machine | Disorder | Unknown loads | Delays | Scramble | Islands | Site | Stall blocks | Blocks, not told |
|---|---|---:|---|---:|---:|---:|---:|---:|
| arm64 | drift 512 | 10% | short | 135377 | 99570 | 85205 | 78740 | 74382 |
| arm64 | drift 512 | 10% | half long | 244444 | 211337 | 194757 | 186045 | 187672 |
| arm64 | drift 512 | 10% | long | 338019 | 297424 | 275755 | 260835 | 276028 |
| arm64 | drift 512 | 30% | short | 135377 | 99570 | 84381 | 78444 | 74382 |
| arm64 | drift 512 | 30% | half long | 416529 | 369488 | 348938 | 336211 | 345593 |
| arm64 | drift 512 | 30% | long | 606377 | 526308 | 488352 | 457895 | 488058 |
| arm64 | drift 64 | 10% | short | 118175 | 90971 | 82792 | 78247 | 74189 |
| arm64 | drift 64 | 10% | half long | 225403 | 200938 | 192303 | 185698 | 187480 |
| arm64 | drift 64 | 10% | long | 312037 | 286316 | 273270 | 257723 | 276228 |
| arm64 | drift 64 | 30% | short | 118175 | 90971 | 83699 | 80524 | 74189 |
| arm64 | drift 64 | 30% | half long | 382477 | 349836 | 343258 | 333320 | 344251 |
| arm64 | drift 64 | 30% | long | 546274 | 492191 | 472186 | 451001 | 483473 |
| arm64 | shuffle 0 | 10% | short | 142016 | 142016 | 123859 | 123060 | 112644 |
| arm64 | shuffle 0 | 10% | half long | 221202 | 221202 | 211160 | 209420 | 211324 |
| arm64 | shuffle 0 | 10% | long | 288540 | 288540 | 280267 | 277923 | 291209 |
| arm64 | shuffle 0 | 30% | short | 142016 | 142016 | 126898 | 126547 | 112644 |
| arm64 | shuffle 0 | 30% | half long | 353325 | 353325 | 350627 | 347784 | 364992 |
| arm64 | shuffle 0 | 30% | long | 509546 | 509546 | 498318 | 494739 | 521010 |
| x86_64 | drift 512 | 10% | short | 140181 | 87332 | 53334 | 53047 | 52857 |
| x86_64 | drift 512 | 10% | half long | 267808 | 212483 | 176233 | 175331 | 176673 |
| x86_64 | drift 512 | 10% | long | 380369 | 311963 | 259142 | 257433 | 263850 |
| x86_64 | drift 512 | 30% | short | 140181 | 87332 | 53401 | 53121 | 52857 |
| x86_64 | drift 512 | 30% | half long | 472541 | 388277 | 324702 | 324003 | 326639 |
| x86_64 | drift 512 | 30% | long | 700471 | 549939 | 436789 | 433191 | 442647 |
| x86_64 | drift 64 | 10% | short | 117836 | 73371 | 49992 | 49795 | 49591 |
| x86_64 | drift 64 | 10% | half long | 241569 | 197869 | 172409 | 172325 | 173455 |
| x86_64 | drift 64 | 10% | long | 346459 | 290490 | 257735 | 256621 | 260425 |
| x86_64 | drift 64 | 30% | short | 117836 | 73371 | 50009 | 49802 | 49591 |
| x86_64 | drift 64 | 30% | half long | 426495 | 358498 | 313974 | 313519 | 316935 |
| x86_64 | drift 64 | 30% | long | 623466 | 495101 | 417984 | 415916 | 425028 |
| x86_64 | shuffle 0 | 10% | short | 123828 | 123828 | 122720 | 122484 | 120244 |
| x86_64 | shuffle 0 | 10% | half long | 216944 | 216944 | 216555 | 216411 | 217638 |
| x86_64 | shuffle 0 | 10% | long | 294047 | 294047 | 293703 | 293557 | 298049 |
| x86_64 | shuffle 0 | 30% | short | 123828 | 123828 | 122851 | 122817 | 120244 |
| x86_64 | shuffle 0 | 30% | half long | 359173 | 359173 | 359805 | 359965 | 364631 |
| x86_64 | shuffle 0 | 30% | long | 523434 | 523434 | 523129 | 522867 | 531506 |

*Not told* means the order was made without knowing which loads are unbounded. A long delay adds 100 ticks.

## Misses

- From 10 to 100 sites, blocks and the instruction level are nearly equal. The gain there comes from ordering the whole window within storage, by single sites.
- Above that, blocks lose to the repeated instruction level in some scenes, as the table counts. They never lose to the plain instruction level, whose results they start from, unless delays are unknown.
- Full shuffles stay far from the bound, on x86-64 above all. Often neither base sequence fits the budget and nothing is proposed. In other scenes an order that fits is found and refused, because the incoming order is faster on paper with ten times the registers.
- Being told about unknown loads costs time when they turn out short.

## Reproduce

```sh
build/stalls-check summaries
build/stalls-check levels
build/stalls-check arm64
build/stalls-check x86_64
bench/stalls/sweep.sh build/priroda-stalls OUT 3
python3 -B bench/stalls/table.py OUT
```

A model result is not a measurement on hardware.
