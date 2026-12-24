# Requests: loads sent up to where their address is known

The owner's design: Priroda works stall by stall, a stall is "where the tracing marks an event where something waits on a cost", and the parent clears false fences. On synthetic flows (IDEAS-2026-12-23.md, third to sixth passes) the one operator that helped every simulated core and hurt none was not reordering by position: it was issuing a load at the point its address became known, its birth, instead of at its use. This stage measures that on real code and applies it where LLVM's own analyses prove it legal.

`bootstrap/llvm/requests.cpp`, in the IR stage after LLVM's optimization pipeline, run on each function before its demands are taken. Switch `STX_REQUESTS`:

- `study`: measure every simple load and write one line per load to `requests-*.tsv` beside the counters. Nothing moves.
- `on`: move each load that can go up across a block or a call. With `STX_REQUESTS_TABLE` set the table is written too.
- unset: the stage does not run; the compiler's output is unchanged.

## Where an address comes from

The address of a load is followed through arithmetic, PHIs and selects to what it is made of.

| Origin | Made of | Can move |
|---|---|---|
| computed | arguments, constants, globals, frame slots, induction variables, arithmetic on them | yes |
| carried | the result of an earlier load or call, known at least four emitted instructions before the load, or known before the load's loop | yes |
| enclosed | the result of a load or call that arrives fewer than four instructions before | no |

## The walk

From the load, instruction by instruction, upward along the dominator tree, staying in the load's own loop. Address arithmetic that the load needs goes up with it. The structural walk stops at the address's birth, the function entry or the loop head, and gives the available lead in emitted instructions (PHIs, markers and operations that fold into an address are not counted), and the calls, stores and branches on the way.

The legal walk stops at the first of:

| Stop | Meaning |
|---|---|
| unequal | the block above can run without the load's block. Rule 11: work rises above a branch only if every way out needs it, so the load's block must post-dominate the block it goes to |
| repeats | control can come back to the block above without passing the load's block, around a loop or a cycle LoopInfo does not name. The block above then runs more often than the load's, although the load's block post-dominates it, and the load would run on every turn (rule 11) |
| store, call | a store, call or other effect that LLVM's alias analysis (BasicAA, scoped no-alias, TBAA) cannot prove leaves the location alone |
| unsafe | an instruction that may not return (`isGuaranteedToTransferExecutionToSuccessor`), with no proof from `isSafeToSpeculativelyExecute` that the load cannot fault above it. The proof is asked again at the final place. Where it holds, the load's UB-implying metadata is dropped |
| ordered | a volatile or atomic access, or a fence |
| handler, loop, wide | an exception handler or a jump that is not a branch; an inner loop between; more than 32 blocks between the two places |
| cache | the safe lead, below |
| registers | the held value would not fit, below |

Every block control can pass through between the new place and the old one is checked as if the load passed all of it. Only moves that cross a block boundary or a call are made. Inside one stretch between calls LLVM's instruction selection and the machine scheduler order the block again, so such a move would not last.

## The safe lead

The sixth pass found the lead safe on every store of the family when it is bounded by one number per platform, set at the family's smallest store. For Arm64 the family is the Pi 4 and the M4:

| Chip | L1 data cache | Line | Lines | Source |
|---|---|---|---|---|
| Cortex-A72 (Pi 4, `hw.model` ARM Cortex-A72 r0p3) | 32 KiB, 2-way | 64 B | 512 | ARM Cortex-A72 MPCore Technical Reference Manual, L1 memory system; line size read from the chip's cache type register (FreeBSD boot log, `64 byte D-cacheline`) |
| Apple M4, efficiency cores | 64 KiB | 128 B | 512 | `sysctl hw.perflevel1.l1dcachesize` = 65536, `hw.cachelinesize` = 128 |
| Apple M4, performance cores | 128 KiB | 128 B | 1,024 | `sysctl hw.perflevel0.l1dcachesize` = 131072 |

The number is 512 lines of 64 bytes. The lines touched between the new place and the old one are bounded from above: a load or store touches its size in lines plus two; a memory copy or set of constant length its length in lines plus two, twice for a copy; a call to a function of this file whose longest path is known at most four lines per tick of it (two instructions per tick, two lines per instruction); any other call or memory intrinsic counts as more than the budget. The A72's two ways can evict sooner than its size suggests; the bound does not model that.

## Registers

A moved load holds a register from its new place to its old one. Prefetch instructions are not used: rule 11 forbids added work. At the IR stage the price is LLVM's live values per instruction, counted per bank by `Lives` (the same count the other IR stages use), with what earlier moves in the function added:

- at every instruction passed, and in every block between, the live values of the load's bank plus one must not exceed the platform's register budget, `stx_priroda::budget(target())`: under the line pricing that is 28 integer (x0 to x28 without x18, which the platform reserves; x29 and x30 hold the frame) and 32 vector on Arm64. Inside the budget a held value is free; beyond it each value that does not fit is an eviction (rules 2 and 12), which is added work, so the hold is refused;
- holds do not stack: a place that a committed move already holds a value over refuses another. Without this rule, on the twelve judge files, seven loads of one unrolled chain in `APInt::multiplicativeInverse` went up into the same block, every place stayed under the budget by the IR count, and LLVM's allocator added 2 spills and 5 reloads in that loop;
- at every call passed, the values live across it plus one must not exceed the most live across any call of the function as it came, nor the registers the call preserves (10 integer, x19 to x28; 8 vector for values of 64 bits or less, d8 to d15; none for wider vectors). So a move never makes the function save one more preserved register at its entry.

These are counts, not an interference check: the allocator can still give a held value a register the function did not otherwise save. The static counts of spills, reloads and instructions against d are the check of this price.

## Readers in a fixed register

A load whose reader is a call's operand, a return or a PHI is not led. Loaded beside such a reader, the load writes the register the reader fixes (an argument register, the result register, the register the join holds the value in). Held over a lead, that register is wanted by other values in between and the value lands in another one, so the reader needs a copy. The lead's own work is unchanged; the copy is added work, and so are the tails the branch folder can no longer merge once their copies differ.

## Where the added instructions came from

The twelve judge files were compiled by d and by d with the switch and stopped after each machine stage (`-stop-after`); instructions and COPYs were summed per function at each stage. With the repeat check in place (398 leads):

| Stage | Instructions added | COPYs added |
|---|---|---|
| instruction selection | +237 | +237: each led value crosses a block edge and gets a virtual copy there |
| register coalescer | −234 | −231 |
| register assignment and rewriting | −11 | 0 |
| branch folder (tail merging) | +55 | +6 |
| block placement (with its tail duplication) | −30 | |
| later passes, to the object | +6 | |

After allocation the leads cost nothing: the twelve files held 8 fewer instructions than d. The excess came from the branch folder, 39 of the 55 in one function (`Verifier::visitMDNode`), and disappeared there with tail merging switched off in both builds. Copies left by the allocator were in functions whose led loads fed calls, returns or PHIs. With those loads no longer led (307 leads):

| Stage | Instructions added | COPYs added |
|---|---|---|
| instruction selection | +214 | +204 |
| register coalescer | −200 | −198 |
| register assignment and rewriting | −15 | −1 |
| branch folder | +2 | 0 |
| block placement | −13 | |
| later passes, to the object | −2 | |

COPYs become machine moves before block placement, so the last rows count instructions only. In the objects, register-to-register moves rose by 12 with 398 leads and by 1 with 307.

The loads that went missing from the objects (31 with 398 leads) were mostly the duplicates tail duplication made: with tail duplication switched off in both builds, 6 went missing instead of 30.

## What it showed

M4, 2026-12-23, compiler at 1bfbbab (the private clang's SHA-256 f51f3eb3…). Weights are LLVM's estimated block visits per entry to the function, from branch weights and loop shape; no measured counts were used (the nested-cost table holds none).

**From structure, on the twelve judge files** (56,314 simple loads, `STX_REQUESTS=study`):

| Origin | Loads | Weighted | Structural lead ≥ 4 (weighted) | Legal lead that lasts (weighted) |
|---|---|---|---|---|
| computed | 48.9% | 4.8% | 2.8% | 0.1% (377 loads) |
| carried | 16.0% | 36.9% | 35.6% | 9.3% (109 loads) |
| enclosed | 35.1% | 58.3% | 0 | 0 |
| computed and carried | | | 38.4% (31,474 loads) | 9.3% (486 loads) |

The weights are concentrated: 1% of the loads hold 92% of the weight, and 9.2 of the 9.3 lasting points are two loops of `APIntOps::pow` and `APInt::multiplicativeInverse`. Unweighted, 0.9% of loads have a lasting legal lead. Between birth and load, alias analysis cleared 90% of the stores and 16% of the calls; 88% of the branches passed were not control-equivalent. The lead the legal walk left unused, unweighted: not control-equivalent 52%, a call that may write 38%, a store 3%, registers 3%, loop 2%, cache 1.5%, no speculation proof 0.1%.

**Static, twelve files, d against d with `STX_REQUESTS=on`:** 402 loads moved, all across blocks, none across a call; spills, reloads and their weighted counts equal, copies +1; instructions without alignment nops +23 of 331,108. The Clang built by d with the switch moved 32,283 of 4,186,038 loads (99 across a call, 1 with a speculation proof); its text holds +0.0067% instructions without nops, among them +914 moves and about 800 fewer loads.

**Run time, twelve files, 12 rounds, paired per round, standard errors in brackets:**

| Layout | Instructions, on against d | Cycles, on against d |
|---|---|---|
| as built | +0.021% (0.005) | −0.115% (0.069) |
| code shifted 16 B | +0.016% (0.010) | −0.087% (0.058) |
| code shifted 2064 B | +0.007% (0.007) | −0.233% (0.058) |
| objects in reverse order | −0.003% (0.008) | −0.129% (0.055) |
| mean of the four | +0.010% | −0.141% |

The renamed stock against stock: −0.022% (0.011) instructions, −0.036% (0.081) cycles. All outputs were identical. Cycles fell under every layout; instructions did not fall, so rule 11 does not hold and the switch stays off.
