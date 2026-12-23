# Priroda at the LLVM ready queue

Priroda chooses the next instruction. LLVM supplies the ready instructions, updates the machine state and performs the move. This is an experimental pre-allocation scheduler for Arm64 and x86-64. The same policy handles every supported region. No prior run or list of winning regions is required.

**Result.** When generating Arm64 code on the M4, the scheduling pass retired 9.78% fewer instructions than stock Clang 23.1.7. For x86-64 output on that same host it retired 14.25% more. The resulting Clang executables showed no clear speed difference. [Measurements](#two-separate-measurements)

## One region

The [builder](tools/build.py) hooks the beginning of [GenericScheduler::pickNode](https://llvm.org/doxygen/classllvm_1_1GenericScheduler.html). Before LLVM issues anything, the adapter describes the region's own dependence graph to [the gate](llvm/gate.hpp), which prices the incoming order, asks [the engine's planner](https://github.com/malkuth-software/stx_priroda/blob/stalls/docs/stalls.md) for another, and prices that. The plan becomes the region's route only if neither clock's finish rises, no register bank's excess over its budget rises, and at least one of these falls, or if it fits the budget and the incoming order does not. Otherwise LLVM's own strategy orders the region, as with the stage off (`STX_STUDY=keep-incoming` keeps the incoming order instead). An equal plan is not taken.

LLVM still says what is legal. [Priroda](https://github.com/malkuth-software/stx_priroda/blob/b25e0547d30de4a01845237cc17f18ad8b1fb40b/docs/ready.md) takes the next instruction of its route from [LLVM's top queue](https://llvm.org/doxygen/classllvm_1_1SchedBoundary.html), and only once LLVM has released it. When LLVM's own cycle model holds it back for a hazard, the adapter lets LLVM's clock advance until the hazard clears, just as LLVM does when nothing is available. If LLVM still withholds an instruction of a winning plan, the rest of the region goes back to its incoming order and `abandoned_plans` counts it. If LLVM withholds an instruction of the incoming order, the earliest released one is taken and the region is counted as strayed. In both cases the order really made is priced. The ordinary LLVM candidate comparison cannot run in a region Priroda owns. LLVM still owns physical operands, implicit flags, alias constraints, allocation, copy fixups and subsequent passes.

The measurements further down were made before this gate existed, with a picker that ranked each available queue and committed every choice.

A read gets a minimum service of four ticks per 64-byte unit, plus a single extra tick per unit on the second clock. A possible alias can add a tick to a write. An actual branch producer receives one extra tick of downstream demand. A reverse walk accumulates those hints along dependence chains. If a load runs long, an independent instruction can fill the gap. The hint is limited by slack in the short case. It cannot make an instruction illegal. Exact ties keep incoming machine order, even if LLVM's queue is reversed.

A region with unpriced work is ordered by LLVM. This covers unknown widths, ordered memory, opaque instructions and unsupported edge shapes. The [adapter](llvm/ready_bridge.cpp) preserves the physical constraints of a divide while pricing its ordinary data dependences. It never speculates across a branch.

## Register pressure is accumulated

The [inspector](../tools/stx/inventory.py) already describes inputs, definitions, uses and exports. Instruction selection can combine or split values. The adapter therefore binds the same information to the **actual machine values** once per region. It uses one local identity per virtual definition, a read list for each instruction and LLVM's existing live interval at the exit. A name without an interval is conservatively retained. The integer and vector banks are coarse, identified through target register-class overlap. No physical register is assigned here.

The [Priroda ledger](https://github.com/malkuth-software/stx_priroda/blob/b25e0547d30de4a01845237cc17f18ad8b1fb40b/src/residency.cpp) credits the remaining consumer as soon as it becomes the last reader. The ready instruction can look up its net change without walking the live state. A net increase past the common budget adds one tick of pressure within available slack. One committed instruction updates the ledger once. LLVM still maintains the machine state needed for legality and allocation. Priroda never calls its hypothetical pressure-delta routine. When a target asks for lane tracking, that analysis stays enabled. Elsewhere the adapter omits the optional pressure tables used by the displaced ranker.

The smaller [shuffleboard case](evidence/controls.json) illustrates the difference between a count and a duration. On x86-64 the same twenty-five local value versions cost 125 integer register-ticks in the short case and 132 with padding. There were 69 candidate lookups and 29 ledger commits. The seven extra register-ticks measure additional holding time for the same values.

This is local accounting. The cursor accepts an externally supplied live-through count. This adapter charges visible machine values and supplies no extra count for untouched values passing through the region. Counting virtual values does not resolve subregister lanes, tuples or fixed physical pressure.

## Clang 23.1.7 on thirteen translation units

| Measured at the pre-allocation scheduler | Arm64 | x86-64 |
|---|---:|---:|
| Regions | 55,060 | 55,011 |
| Instructions issued | 219,004 | 219,836 |
| Choices with alternatives | 100,557 | 87,237 |
| Choices with timing information | 98,643 | 83,102 |
| Stable choices in unpriced regions | 1,914 | 4,135 |
| Constant-time pressure lookups | 476,569 | 242,024 |
| Ledger commits | 215,800 | 205,962 |
| LLVM candidate comparisons with original policy | 752,374 | 237,859 |
| LLVM candidate comparisons under Priroda | 0 | 0 |
| Different final region orders | 15,885 | 16,859 |
| Mandatory edges checked | 257,060 | 470,751 |
| Spill sites, original → live | 6,875 → 6,857 | 3,020 → 3,061 |
| Reload sites, original → live | 10,055 → 10,085 | 5,394 → 5,405 |

Counts are static. [Per-file evidence](evidence/live.json) includes the instruction counts, decisions and observed effects. The original scheduler could use both ends of the graph. Priroda walks forward. The comparison includes this direction change. It does not isolate the contribution of the delay hint.

The [controls](evidence/controls.json) include the original shuffleboard challenge, two alias contracts, fixed divide operands, variable shifts, conditional consumers, a guarded load, barriers and a vector loop. The loop kept the same packed arithmetic counts on both targets. Each native worker checked 1,032,768 input tuples and lengths 0 through 257. The [Arm64](evidence/native-arm64.json) and [Linux x86-64](evidence/native-linux.json) results agree with the references. These checks do not establish general semantic equivalence or a runtime lower bound.

## Two separate measurements

**Cost to compile.** These are differences in retired instructions relative to each run's stock compiler. Negative numbers mean less work. Both targets were compiled on the same M4 from frozen, optimized bitcode. The last column covers the entire code-generation invocation, summed over both targets, including startup, register allocation and emission. It excludes parsing and IR optimization.

| Pressure handling | Arm64 scheduling | x86-64 scheduling | Combined scheduling | Combined invocation |
|---|---:|---:|---:|---:|
| [Initial live picker with per-candidate pressure simulation](evidence/all-pressure-queries.json) | +17.94% | +25.69% | +20.36% | +0.97% |
| [Local ledger, LLVM pressure tables still built](evidence/ledger-with-tables.json) | −5.54% | +22.02% | +3.05% | +0.35% |
| [Local ledger, unused tables omitted](evidence/passes.json) | −9.78% | +14.25% | −2.28% | +0.12% |

The last row is the shipped experiment. The first two are development measurements. All three give Priroda the whole available queue. The transition from the first to second changes both the bookkeeping and the influence of pressure on priority. The last transition removes unused LLVM bookkeeping only. The 26 object pairs and the per-unit scheduling counters matched before and after that removal. The build keeps target-requested lane tracking. No previously measured orders or per-region selection masks enter the live code.

In two reversed-order rounds, the Arm64 scheduling pass used 9.77% and 9.79% fewer instructions. The x86-64 pass used 14.20% and 14.30% more. Aggregating the two rounds, the Arm64 code-generation invocations used 0.30% fewer instructions and took 0.70% less wall time. The x86-64 invocations used 0.56% more instructions and took 0.37% more wall time. Both targets together took 0.18% less wall time. These measurements do not establish a whole-build speedup.

**Speed of the generated program.** [Six paired Arm64 runs](evidence/runtime.json) tested two private Clang programs. Twelve of thirteen replaced object files differed. Every other library member was the same. Their scheduling code was stock LLVM. Syntax checking, precompiled header creation, bitcode generation and native emission produced matching diagnostics and artifacts. The measured objects were built with the ledger and matched the final version byte for byte.

Median changes were +0.00166% in retired instructions, −0.10% in cycles and +0.33% in elapsed time. Each program won three elapsed-time comparisons. The shared worker's elapsed differences ranged from −12.64% to +41.65%. The runtime result is inconclusive.

[Build and reproduce the experiment](REPRODUCE.md).
