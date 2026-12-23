# What a scheduling decision can say

## Legality

The insertion point is the pre-register-allocation scheduler in LLVM 23.1.7. The [probe builder](tools/build_probe.py) verifies the final comparison in `GenericScheduler::tryCandidate` before replacing it. The change is restricted to candidates from the same end of the same live scheduling region. Both are already being considered by LLVM. A preference between top candidates uses increasing priority rank. A preference between bottom candidates uses decreasing rank. Any missing or refused rank falls through to the original node number comparison.

The rank is a permutation of existing scheduling-unit IDs. The interface cannot express a new instruction, change an operand, bind a physical register, splice basic blocks or drop a dependence. LLVM still constructs and mutates its [scheduling DAG](https://llvm.org/doxygen/classllvm_1_1ScheduleDAGInstrs.html), owns the queues, handles pressure, constraints and hazards, moves instructions, allocates registers and emits code. Some targets and scheduler strategies bypass this tie entirely.

| Information | Where it lives | Treatment |
|---|---|---|
| Register classes, fixed registers, pairs, ties, early clobbers and aliases | Machine instructions, operands, register info and the allocator | Preserve all of them in LLVM. Count representative operands in the inspection pass. |
| Implicit reads and writes including flags | LLVM operands and register dependencies | Retain data, anti and output precedences. Match the exit branch against assigned register uses, including physical overlap. |
| Dependencies on memory | Machine memory operands and machine scheduling edges | Preserve the graph. Re-query selected origins only for source diagnostics. |
| Target hazards, bundled instructions and side effects | Target hooks, descriptors, scheduling policy and boundaries | No movement across region boundaries. Decline unsupported instructions and barriers. Preserve the target's checks in LLVM. |
| Machine time | Two fixed resource budgets plus supplied transfer intervals | Estimate costs. No semantic permission flows from timing. |

The inspectable graph has 2 through 29 real nodes in forward order. Entry and exit remain fixed. Each internal edge sets a bit in a predecessor word. A second word marks actual completion waits for data and memory. Other edges restrict order. LLVM's positive latency values are counted separately. They can be performance hints and are never treated here as a complete architectural hazard description. The proposed order conservatively includes [weak preferences](https://llvm.org/doxygen/classllvm_1_1SDep.html). An independently observed LLVM order has to satisfy the strong edges. The observer checks each pick against the ready end, uniqueness and coverage, then checks all projected strong edges. Unsupported shapes retain the normal compiler behavior. A partial constraint projection is never used to move an instruction independently.

A legality theorem would need an explicit premise stating that the frontend supplies every mandatory constraint or that a trusted target transition admits each step. A proof that a permutation respects the projected edges establishes only that proposition. It cannot establish the completeness of the input, correct lowering, target semantics or better performance. The verifier, native controls, and equivalence of particular artifacts are experimental evidence. This study contains no end-to-end semantic proof.

## Transport and transformation

All times are ticks. One ordinary transform costs 1, a product costs 3, and a division costs 12. The coarse opcode grouping is in [the adapter](llvm/bridge.cpp). Memory opcodes take their transfer class first, including folded arithmetic. Unsupported mixed read/write instructions, ordered accesses, volatile operations and atomics refuse ranking. The simple model does not try to split folded instructions into micro-operations.

| Budget | Issue per tick | Combined memory launches | Store launches | Product or divide launches |
|---|---:|---:|---:|---:|
| Arm64 | 2 | 1 | 1 | 1 |
| x86-64 | 4 | 2 | 1 | 1 |

These are the shared Priroda issue and memory budgets. There is no CPU selector. The release dispatcher has integer/vector budgets of 8/8 and 6/4 respectively. This adapter feeds it ordering masks and anonymous operations with no exported value lifetime. Consequently those abstract register budgets do not measure machine register pressure here. Physical pressure and allocation stay with LLVM. The calendar applies the extra one-store limit when checking either order. Long transforms use a pipelined launch slot with a separate completion date.

The [machine memory operand](https://llvm.org/doxygen/classllvm_1_1MachineMemOperand.html) supplies the transfer width and minimum alignment. The width describes the bytes accessed by this instruction. It does not establish the capacity of the containing object, the trip count of a loop, the cache contents or the cost of a function call. Unknown sizes, multiple memory operands without a supported single extent, scalable sizes, invalid alignment or line width, and overflow have no usable finite upper price. The diagnostic can report an earlier reason for refusal, such as an ordered access. It also preserves the unknown-width count.

For a known positive width W, power-of-two line width L and guaranteed power-of-two alignment A, the possible starting offsets are multiples of min(A,L). The line count is bounded by

- at least 1 + floor((W − 1) / L)
- at most 1 + floor((W − 1 + L − min(A,L)) / L).

The implementation uses quotient and remainder to avoid overflowing the numerator. A 64-byte transfer at 64-byte alignment spans exactly one 64-byte line. The same transfer at 4-byte alignment may span two. The per-line read interval is [4, 300] with nominal 8. The write interval is [1, 300] with nominal 2. The top value is a scenario covering transport, including possible ownership and displacement costs. It is neither a physical upper bound nor a promise about cache misses. The nominal price uses the minimum line count. The worst scenario uses the maximum. A missing machine measurement falls back to the LLVM target line width if known. This study supplied 128 bytes for the Arm64 profile and 64 bytes for x86-64, measured on the two workers. The same nominal charge applies on both.

## Conditional readiness and uncertainty

The exit node may have dependencies for values live into successor blocks. For a conditional branch the adapter requires a real register read and matches that register against the assigned data edges into the exit using LLVM's register overlap relation. Missing inputs or a missing producer cause refusal. A recognized decision's availability is the latest completion of these producers. No branch is predicted and no operation crosses it. In particular a load in the guarded successor remains there. Making a flag available earlier does not establish that the branch will issue or resolve earlier in hardware.

For a proposal, the engine uses one of three priorities. The fixed priority uses nominal service. The spread priority uses the upper charges. The predicate priority adds one serial region length to the downstream demand of its producers. It is a deliberately strong preference. This extra demand disappears when we price the resulting order. The public graph format can represent incoming release dates and trailing demand. They are zero in this LLVM adapter. Release dates affect the independent calendar; the current dispatch priority uses the demand and predecessor information. This study never invents path probabilities.

Some memory-order edges in LLVM indicate possible aliasing. The diagnostic queries [LLVM alias analysis](https://llvm.org/docs/AliasAnalysis.html) for simple, precise, nonvolatile, zero-displacement IR pointer origins. Same-origin, displaced, missing, overlapping and ordered cases are kept distinct. For a single candidate edge with no parallel constraint, a private diagnostic copy can ignore just the completion wait, with the order held fixed. This measures possible exposure. It does not permit a reorder, establish disjoint storage or imply cumulative savings across several edges. No such edited graph is fed to the scheduler.

## Checking a whole interval without enumerating orders

For any **fixed** legal order the calendar starts an operation at the maximum of the previous start, release date, launch-slot availability and completion of its wait predecessors. A slot becomes available one tick after its last launch. Completion adds service time. Region finish is the maximum of completion plus trailing demand. Predicate availability is the maximum over its producers.

Expansion gives a maximum of affine path expressions. Each uncertain service duration occurs on a path zero or one times. No later operation can feed back into an earlier one. The issue calendar contributes only constants and previous launch paths. This matters because the two orders must see the **same** latency for a given operation.

Write the candidate observable as max over terms A and the baseline as max over terms B. At any latency assignment, choose an active candidate term a. Raise every duration occurring in a to its upper endpoint and lower every other duration to its lower endpoint. For every baseline term b, the difference a − b cannot decrease. In the first set each coefficient difference is zero or one. In the other set each is zero or minus one. The minimum over b therefore cannot decrease. The candidate maximum at that corner is at least the value of a. Consequently one corner per distinct candidate path support suffices for the worst signed difference, even for continuous independent intervals. The same argument applies to the predicate observable. It does not extend automatically to cache interactions, data-dependent issue policies, value-dependent control flow or a different resource calendar.

[The C++ checker](window.cpp) tracks supports as bits and stops at 64 distinct sets. It declines a larger problem. [The independent Python audit](tools/audit.py) carries the maximum constant for each affine term instead. A separate C++ reference explores every integer assignment in a small test grid. None of these methods searches permutations.

A useful three-instruction test has two independent reads and a one-tick consumer of the second read on Arm64. With both reads at four ticks, swapping them reduces finish from six to five. At 300 each the same swap reduces 302 to 301. With only the first at 300, the swap increases 300 to 301. Checking the uniform endpoints alone misses the regression.

## From a rank to a realized order

A proposed rank must be non-regressing on both observables over the scenario box and strictly improve at least one nominal observable relative to incoming order. LLVM may realize only a subset of the proposal and stock LLVM can already improve that order. Both effects matter. The offline selector compares **the realized orders** in two compilations. It checks equality of the timing projection and observable instruction descriptors, then admits only a robust improvement over stock. A later review run audits all selected and withheld orders against those records, with the compiler's machine verifier enabled. The quiet output must equal the reviewed object byte for byte. A driver fails the measurement on divergence. This is a repeatability protocol for fixed inputs, not a general guarantee on new code.

The reusable key contains the architecture, predicate mask, original site order, predecessor and wait masks, service classes, low, typical and high durations, release and demand. The live table retains 128 entries per active worker. The bucket index can collide. The key comparison is exact, including durations and dates omitted from the index. A collision evicts an entry. The table retains neither instruction addresses nor final LLVM picks. The held-out experiment uses unbounded offline dictionaries and is separate from this live table.
