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
