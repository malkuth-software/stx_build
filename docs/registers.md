# Priroda assigns the registers on Arm64

The owner, 2026-12-23: "Yes, own registers". Priroda decides which value gets which register, which value gives its register up when none is free, where that value is saved and reloaded, and which copies vanish because both sides share a register. LLVM says what is legal. Each version's design is written before its code.

There are three versions. The third holds one register budget across a loop and its children, with saving and reloading as edges of the graph it optimises (`STX_REGISTERS=budget`, designed in the next section, not built). Of the earlier two, the first walks the values in line order and gives each value one register over its whole life (`STX_REGISTERS=own`). It lost in loops, and the owner asked for it to be rebuilt bottom-up by loops: "Rebuild bottom-up". The second (`STX_REGISTERS=loops`) follows the third. The first version stays selectable and its design is kept below as history.

## Where it plugs in

LLVM 23 builds the optimized register allocation stage in `TargetPassConfig::addRegAssignAndRewriteOptimized`: the allocator, then `addPreRewrite`, then `VirtRegRewriter`. AArch64 adds its post-coalescer pass before that and calls the generic one. The private compiler already replaces three LLVM files through overlays ([the builder](../bootstrap/tools/compiler.py)). A fourth overlay, of `llvm/lib/CodeGen/TargetPassConfig.cpp`, changes that one function:

```text
Priroda's allocator            decides every function it handles, leaves the rest untouched
LLVM's greedy allocator        with a filter: allocates nothing in a function Priroda handled
addPreRewrite, VirtRegRewriter and everything after: unchanged
```

The two passes are added only when the target is Arm64 and `STX_REGISTERS` is `own` or `loops`. Otherwise the overlay adds `createRegAllocPass(true)` exactly as LLVM does, so a build without the switch is the stock pipeline. The switch is read once, when the pipeline is built, and is off by default under the judges: a stage is on by default only once real programs built with it win.

Greedy keeps its usual position and all its inputs. Its filter (`RegAllocFilterFunc`, LLVM's own hook for allocating some registers in a separate pass) answers "not mine" for every virtual register of a function Priroda handled, so greedy's `hasVirtRegAlloc` returns at once and changes nothing. For a function Priroda did not handle, the filter answers "mine" for every register and greedy runs as it always does.

`-regalloc=` is not used. That option replaces greedy with one pass and gives nowhere to send a function back to. It also makes AArch64's `usingDefaultRegAlloc()` false, which drops its A57 floating-point balancing pass, so the pipeline after the allocator would change. The pass is registered with LLVM's pass registry under the name `priroda-regalloc`, so `-print-after`, `-stop-after` and the verifier name it.

The allocator is `scheduler/llvm/registers.cpp`, beside the machine stage, and links into the private Clang with the other components.

## The third version: one budget over two levels (`STX_REGISTERS=budget`)

The owner, 2026-12-23: "compilers dont have perfect forecasting. so we dont really know when to transition behavior or forecast uncertainty." Then: "design it so that it can hold a larger state engine that aware a budget must be shared across two levels, and optimize against that with the lowering and raising as part of the graph."

### Why the second version lost

It took two decisions before looking at what they depend on, and then froze them.

- **A child was bound before its parent was seen.** Each loop was given real registers before the loop around it was solved. Where the parent wanted another register, a copy went on the edge. Copies were 19% above greedy's.
- **A value's state could change only at a loop's edge or a block's.** Inside a loop a value kept one register throughout, or gave it up whole or block by block. In a loop that makes calls it was stored where greedy keeps it in a register up to the call. Spills were 47% above greedy's.

Neither decision depended on anything uncertain. The loop body, the positions of the calls, and what is live at each instruction are all known before allocation starts. Only how often each block runs is a forecast. This version decides each transition where its facts are available, and prices the forecast as an interval.

### Terms

- **Level.** A tile: a loop from MachineLoopInfo, or the function body. Its children are the loops directly inside it.
- **Point.** A place between two instructions on Priroda's line, or a loop edge.
- **Residence.** At each point where a value is live, it is in a register or in memory.
- **Lowering.** A value leaves its register for memory: a store, or nothing if memory already holds the same value.
- **Raising.** A value comes back from memory to a register: a reload, or a recomputation from values already in registers, where LLVM's rematerialization test allows it.
- **Budget.** At each point, the allocatable registers of each bank, less those fixed there (arguments, results, reserved registers). A tuple counts as its width. Across a call only the callee-saved registers in use count.
- **Price of a register at a point, λ(p).** What one more register at p is worth. This is the continual cost-pressure profile the owner asked for: high where values compete, zero where registers stand empty.

### The graph

A value's residence over a function with branches and loops is a labelling of every place it is live, not a path along the line. Where control joins, every incoming edge must agree with the state at the block's entry or pay a transition on that edge, and a loop's back edge closes a cycle. A single pass along the line is exact only on a straight line or a tree, so the graph below is solved as a labelling.

**Places.** A value has a node only where something can change:

- each instruction that defines or reads it;
- each call it is live across;
- each block entry and exit where it is live;
- the edges split as in the second version.

Each gap between two consecutive nodes of a block is a place of its own, so a lowering can sit just after one node and a raising just before the next. The gap carries the register cost of the instructions it spans. A cost charged only when both ends of a gap are in a register cannot be cut exactly (it is not submodular). A binary for the gap can.

**Two binaries per place.**

- *In a register.* A use requires it, and a definition sets it.
- *Memory valid.* Memory holds the value's current definition. A definition clears it. Between definitions it can only turn on, which is a store, and never turns off. Wherever the value is not in a register, memory must be valid, unless LLVM can recompute the value, in which case raising is a recomputation and no store is needed.

| Change between consecutive places | Cost |
|---|---|
| register to register | one unit of the budget at each instruction the place spans, priced by λ |
| leaving the register (lowering) | nothing in itself; it needs memory valid |
| memory valid turning on (a store) | one store, weighted by the visits of its place |
| entering the register (raising) | one reload, or the recomputation's instructions, weighted by visits |

A change between places in one block sits there. On a control-flow edge it sits at the end of the block it leaves, if that block has one successor, or at the top of the block it reaches, if that block has one predecessor. On a critical edge that was not split, nothing may change. Loop edges are split as in the second version.

Every cost above is a term on one binary or on two that is zero when they agree, and every rule is an implication between two binaries. So one value's problem, at fixed prices, is a minimum cut, and the cut is exact.

So every place a value can change residence is an edge, and where to save and reload is part of the same optimisation, not a repair made after it. A value can be lowered just before a call inside a loop and raised after it. The second version could not do that. The costs are in the unit the judges count: instructions, weighted by visits.

### One budget held across two levels

The engine holds a tile and its children in full: every value and every point of both levels in one graph, with one budget at each point and one price field λ over both levels. A value the parent keeps across a child takes a unit of the budget at every point inside that child, so it competes there with the child's own values. Nothing is committed in the child before the parent's demand is known.

Deeper levels are not held in full. Each solved pair passes up a curve: for h = 0, 1, … R values the parent keeps through it, the least cost of its interior, together with the lowering and raising it needs at its edges. Since the curve assumes the cheapest state at the edges for the values it uses, it is a lower bound for the grandparent. The design's rule is "a lower bound always, an upper bound sometimes", and here the upper bound is the cost of the plan actually bound.

- **One curve per bank.** The two banks never share a register, so a pair's interior cost separates by bank: h = 0…31 for general registers, h = 0…32 for floating point. A value kept through a child counts against the budget at every one of the child's places, so it counts against the callee-saved budget at the child's calls.
- **The curve carries the pair's dual value,** the lower bound, not its repaired plan's cost. Otherwise it would not be a lower bound for the grandparent.
- **A grandchild in the grandparent's graph.** A value live through the grandchild and unused in it is one place there, priced by a dual μ of that grandchild per unit. The grandchild adds the least of curve(h) − μ·h over h. μ is raised and lowered like λ. A value used in the grandchild stops at its edges with no state imposed, which only weakens the bound. The down pass solves the grandchild again for the h chosen.

The order of work:

1. **Up.** In post-order, each tile is solved together with its children in full and its grandchildren as curves. Its own curve then goes up.
2. **Down.** From the root, each level is solved again with its parent's choice fixed at its edges: the values kept through it, and the residence of each value at each edge. Its residences are then final.

### Solving with prices

With λ fixed, values no longer interact. Each value's labelling is one minimum cut of its own graph, paying λ(p) for every point it holds a register. λ changes only the register costs, which are the edges from the source. The next step's cut therefore starts from the last step's flow: an edge whose capacity falls below its flow keeps its flow, and the difference is added to its edge to the sink as a constant (Kohli and Torr's dynamic cuts). Each place keeps the amount so moved, and a later price is set on top of it. λ is raised where the budget is exceeded and lowered where registers stand empty, for a fixed number of steps, in integer arithmetic.

- **Lower bound.** At every λ, the total is a lower bound on the least cost of the model (the Lagrangian dual). It holds always and is reported per function.
- **Upper bound.** A feasible plan is the last paths repaired in line order. At each point still over budget, the value whose lowering costs least is lowered. That plan's cost is the upper bound.
- **Stop.** A level stops when the two bounds are closer than the gain being decided.
- **Determinism.** The number of steps is fixed, and ties are broken by line order, then by value number.

The lower bound also says where greedy is already at the floor of this model. In a function where greedy costs no more than our lower bound, no plan of this model beats it, and the function is named in the report.

### Prices

The owner, 2026-12-23, relayed by the coordinator: "id say the reason the greedy sometimes wins is that our amoritization schedule isnt actually fully correct yet. it may mean that the cost to retire something isnt priced in. it may also ignore a small difference between time for different kinds of fundemental ops."

So each kind of instruction an allocator adds has its own price, in cycles per visit. A price has two parts:

- **Retirement.** Every added instruction pays the larger of one issue slot (one over the issue width) and one slot of the pipe its kind needs (one over that pipe's throughput). This is paid even by an instruction nothing waits on.
- **Wait.** The time its consumer can wait on it: the latency, less what the instructions between it and its first reader cover at the issue width. Nothing waits on a store. A reload or a recomputation waits its latency less that cover, and so does a move.

There is no target chip. Each price is an interval over the Arm64 family: Cortex-A72, the lesser core, at one end, and the M4 at the other.

| Kind | Cortex-A72 | M4 |
|---|---|---|
| Issue width | 3 µops per cycle (dispatch, §4.1) | 8 (measured: independent adds run at 7.6 per cycle with the loop's own instructions) |
| Store (a spill): retirement | 1 (one store pipe, throughput 1, §3.9) | 0.5 (measured: 2 stores per cycle) |
| Load (a reload): retirement | 1 (one load pipe, throughput 1, §3.8) | 0.33 (measured: 3 loads per cycle) |
| Load: latency | 4 (L1 hit, immediate offset, §3.8) | 3.0 (measured: a random cycle of loads through 8 KB) |
| ALU op (a move, a recomputation): retirement | 0.5 (I0/I1, throughput 2, §3.3–3.4) | 0.15 (measured: 6.75 dependent-free adds per cycle) |
| Move: latency | 1 (MOV is an ALU op, §3.4) | 0.9 (measured: a chain of dependent moves; they are not removed at rename in a chain) |
| Recomputed op: latency | 1 (§3.3–3.4) | 1.0 (measured: a chain of dependent adds) |
| Callee-saved save and restore, per register | 1 (half a store pair and half a load pair) | 0.42 |

The A72 figures are from Arm's Cortex-A72 Software Optimization Guide (UAN0016A, 2015), sections as given. The M4 figures were measured on the M4 under the measure lock with retired instructions and cycles from `rusage`, each kernel at two lengths, best of five (tools in work/priroda, bench.c). One measured fact is not used: a load whose address is its own value runs at 0.35 cycles, because the M4 predicts it, so the latency was measured on a random cycle. A store followed by a reload of the same slot took 3.75 cycles per pair.

The plan is solved at the lesser core's prices. It is priced at both ends and kept only where it costs no more than greedy at either end and less at one, so it is never worse on the lesser core or on the M4. For the bound at the M4 end, `STX_REGISTERS_END=m4` solves at the M4's prices. The report prices any allocation, greedy's included, with the same table: each spill, reload, recomputation and copy by its block's visits and its distance to its first reader, and each callee-saved register given a value by its save. Copies are reported apart from the price, because the plan does not choose the copies the program has.

### The forecast as an interval

Each block's visits are an interval. One end is LLVM's estimate; the other is the count recorded in the index (`STX_NESTED`) where it has one for that block. Where the index has no count, the interval is the estimate alone.

Checked 2026-12-23: the index records no block counts. `index.bin` holds one record per function symbol: work, chain, depth, the count of incoming calls and flags. It is a static call-cost table built from the first round's objects, and its collector stores no execution profile. So every interval is LLVM's estimate alone, and each level is solved once. The two-ended solve stays for when recorded counts exist.

The level is solved at both ends. Each plan is priced at both ends, and the plan whose worse cost is smaller is kept. A transition that wins only at one end of the interval is not taken on that evidence.

### Binding real registers

When the residences are fixed, physical registers are given top-down: the root, then each child. A value that stays in a register across a child's edge is one path in the graph, so the binding sees both sides and keeps one register for it. A move goes on the edge only where the child's constraints forbid that register (fixed registers, classes, tuples). Such a move is counted as forced.

LLVM still answers legality: AllocationOrder, LiveRegMatrix, register classes and sub-registers. Where the count fits the budget but no physical register does, λ at that point is raised by one step and the level is solved again. After a fixed number of tries, the function goes to greedy and is counted with its reason.

**Callee-saved registers** are a variable of the root: using m of them costs m saves and restores, weighted by entries to the function, and makes m the budget across every call. The root is solved for each m from 0 to the bank's count, and the least is kept.

### What stays from the second version

These are kept:

- tiles from MachineLoopInfo;
- critical edges split, now only where code goes;
- the five flattened functions;
- the same-value merge of copies, no longer used by the third version (a function left to greedy must reach it unchanged);
- sibling spill slots (`setIsSplitFromReg`);
- the counters `inside`, `flattened`, `entry_unsplit` and `left_lanes`;
- the tests `programs.py`, `merges.py` and `loops.py`.

### What it must show

1. **Static, twelve files, in LLVM's order and in d order.** Weighted spills, reloads, copies and recomputations together no higher than greedy's. Forced moves against the second version's 64,123 edge copies. Per function: lower bound, plan, the gap between them, and greedy's cost.
2. **Run time.** Twelve rounds under the lock: d with greedy against d with budget, with the renamed stock for noise.
3. **Stock bytes without switches, determinism over two runs, and the tests plain and sanitized.**

### What the build added to the design

The code is scheduler/llvm/budget.cpp (the solver, which knows no LLVM) and the third version's part of scheduler/llvm/registers.cpp. It follows the design above, and adds these details, each forced by the twelve Clang files or by the lower bound:

- **Two points per instruction.** Each instruction has a use side and a definition side. A value read for the last time takes the use side only, a definition takes the definition side, and a value live through takes both. So the budget at an instruction is what is live as it reads or as it writes. Only a call's definition side is across the call: its budget is the callee-saved count.
- **One state for a loop a value passes unused.** In a pair, a value live through a child and unused in it is one place over all that child's points, priced also by the duals of the grandchildren under it. The final plan therefore keeps such a value in a register through the whole loop, or in memory through all of it. This is what makes the grandparent's lower bound hold for the plan that is bound: with a different state in places, a plan could undercut the curve.
- **Curves at the full callee-saved count.** Every budget depends on the callee-saved count m and the units kept through h only by m − h. A curve is computed once, at the full count M, over h = 0…H+M, and read at h + M − m. The first build computed it at M and read it at h. The root's choice of m then did not see what deep loops would lose with fewer registers: one DenseMap move kept m at 0 and put a recomputation 400 visits deep.
- **Fewer curve points, still a bound.** A curve is solved at h = 0…4 and then at steps of half again. Between two solved points it keeps the lower point's bound, which is still a lower bound because the least cost never falls as h grows.
- **Decisions use repaired costs.** Each curve also carries the repaired plan's cost. The choice of m and a pair's repaired cost use that, while the bound uses only the dual value.
- **Leaving a level, valid memory does no harm.** In the down pass, a place where a value enters a level takes both its residence and its memory's validity from the level around. Where it leaves, it takes its residence, and memory's validity only where the level around relies on it. The level around bounds a grandchild without imposing a state at its edges, so it can mark memory invalid on leaving where the child cannot lose validity without a definition.
- **Price steps.** λ and μ move by Polyak's step towards the best repaired cost, halved after three steps without a better bound, in integer arithmetic. λ is capped at 2^24 per point, so that no sum of prices reaches the cost that forbids. The bound is at least zero, since every cost is. The first build used a fixed schedule, and its dual values fell far below zero.
- **The repair ranks before it cuts.** At a point over its budget, candidates are ranked by what their neighbours alone say lowering costs: a raising back, and a store if memory is not yet valid. Only the candidate chosen is cut exactly. This, and 16 price steps (8 for curves), brought compile time from 33 times greedy's to 2–9 times on the files tried.
- **Binding.** Regions across a call go first, since only the chosen callee-saved registers suit them; then the levels top-down along the line. The registers of copy partners are hints. The count model cannot see register identity. A region that crosses one call needs a callee-saved register over its whole life, so eleven such regions can overlap away from any call although no call has more than ten across it. Where no register fits, the budget is one unit less on that region's points and the whole plan is solved again (the design's "λ raised by one step", applied to the budget). The fourth try splits the region along the line into parts that each find a register, with a forced move where two parts meet, never across a critical edge that was not split. Splitting at once put moves in hot blocks: in `MachineSchedulerBase::scheduleRegions` they were 6,770 of the 6,953 visits per entry of copies above greedy's.
- **Residences as code.** Each region becomes a register of its own. A memory register receives the stores, as copies, and gives the raisings, and is then spilled by LLVM's spiller, so the copies become stores and reloads in the original's stack slot. A recomputation is LLVM's `reMaterialize` of the original's definition at the raising. A recomputable definition left without readers is removed: AArch64's pseudo expansion turns a dead `MOVi64imm` into a lone `MOVK` that reads an undefined register. At one anchor, changes go in three passes: at the top of a block an edge reaches, inside blocks, at the end of a block an edge leaves.
- **Values with lane-tracked sub-ranges** are held in a register at every place.

The fourth round (commit 46b956a) found the following against greedy priced in the same terms:

- **The cuts were not least.** The first warm start set a rising price on the source edge alone, so the shift it had moved onto the sink edge was lost, and the cut solved a cheaper problem than the one priced. Against every labelling of 90,232 small random values under prices that rise and fall (tests/registers/cuts.cpp), 14,711 of its energies were wrong, some below zero. The bounds of the third round's report were therefore not bounds. The flow is now Boykov and Kolmogorov's, over one terminal residual per node, and each place keeps its shift: 0 of 90,232 wrong. A cut of the same shape is kept between the solves of one problem (each callee-saved count of the root, each retry, each curve point), so only the cuts whose prices changed are found again.
- **One price model.** The report prices any allocation, greedy's included, as the plan does: weighted spills, reloads and recomputations, and a save and a restore (512, two instructions per entry) for each callee-saved register given a value. LLVM's spiller marks no recomputation, so recomputations are the recomputable instructions after allocation less those before. The third round priced greedy at every callee-saved register written, the link register included, which every call writes.
- **The link register.** It is in the callee-saved list, but every call writes it. In a function that calls, it holds nothing across a call and the prologue saves it anyway: the model counts it as caller-saved and the report does not price it. In a leaf it is one more callee-saved register. Counted as callee-saved everywhere, it took a unit at every call when a curve was computed at the full count, so a curve read at fewer registers was too high and the bound with it (`SchedBoundary::pickOnlyChoice`: bound 6.0 against greedy's 4.0).
- **Options greedy has.** A physical register that holds a copy of a value still live is shared by the part of that value the copy reads, as LLVM's interference check allows (CoalescerPair). A call whose mask preserves a caller-saved register adds that register to the budget across the call: a destructor that returns `this` keeps it in x0 (`ValueDecl`'s deleting destructor: greedy 0, the bound 2.0 before and 0 after). A physical register held at a point counts against a plan with m callee-saved registers only if it is caller-saved or among the first m.
- **The plan is raised back where registers are free.** The relaxed labels can leave a value in memory where the budget has room, and the repair only lowers. After each solve, each value in turn is cut again with the others held, priced zero where a register is free and forbidden where none is. A labelling is taken only if it costs less and stays within the budget. Without the budget check, a place joined to a use was taken over budget, and its false upper bound cut the callee-saved sweep short.
- **Greedy is the floor.** `STX_REGISTERS=price` runs LLVM's greedy unchanged and writes each function's price (`STX_REGISTERS_PRICES`). Given that table (`STX_REGISTERS_GREEDY_PRICES`), the third version leaves a function to greedy wherever greedy costs no more than the plan. Nothing changes before that choice: no merge of copies, no split edge, no renumbering of slots (which sizes greedy's intervals). So a function left to greedy compiles as LLVM compiles it. Critical edges are split at realization, and only where a change puts code; a change on a critical edge is priced at the edge's visits.
- **Retries.** A retry after a binding failure solves every callee-saved count again, because the cheaper answer can be a smaller count. Its budgets are only lower, so each count's bound from the first try still holds: counts are taken in the order of those bounds, and one whose bound with its saves reaches the best plan so far is not solved. Holding the first try's count instead made `DenseMap<.., SmallVector<..>>::moveFromOldBuckets` cost 30,790 visits per entry against greedy's 7,124.
- **A place's changes are one parallel copy.** The plan and the binding read all changes at one place as simultaneous, so one value's part may leave a register as another's enters it. The code is emitted in that order: stores, then moves so that no register is written while a move still reads it, then raisings and recomputations. Emitted in value order instead, 26 functions failed LLVM's interference check after realization. A cycle of moves is refused; there were none.
- **The repair sets a refused candidate aside.** Lowering a place joined by a frozen edge to a use leaves its value no cut; the repair tries the next candidate instead of failing.

### What it showed

Twelve Clang files with `-verify-machineinstrs`, weighted by LLVM's estimated block frequencies, in visits per entry (bootstrap/results/registers-budget-2026-12-23.txt). The target's sum is spills + reloads + copies + recomputations. The saves are the callee-saved saves, two instructions per register written, per entry.

| Order, allocator | Spills | Reloads | Copies | Recomputations | Sum | With saves |
|---|---|---|---|---|---|---|
| LLVM's, greedy | 2,684.7 | 9,261.0 | 244,258.1 | 0 | 256,203.8 | 280,965.8 |
| LLVM's, budget | 7,894.3 | 13,296.0 | 242,758.4 | 3,045.2 | 266,993.9 (+4.2%) | 279,945.9 (−0.4%) |
| d, greedy | 2,361.3 | 8,663.2 | 244,884.2 | 0 | 255,908.6 | 280,680.6 |
| d, budget | 7,568.0 | 12,753.1 | 243,412.2 | 3,080.9 | 266,814.2 (+4.3%) | 279,722.2 (−0.3%) |

- **Coverage.** In LLVM's order the plan was bound in 2,960 of 3,049 functions. 87 went to greedy before any code changed (binding 54, plan 32, class 1), and 2 were abandoned after the residences had become code.
- **The bound held.** The lower bound was at most the plan's cost in every planned function.
- **Forced moves.** 2,884 in LLVM's order (1,211.8 visits per entry), against the second version's 64,123 edge copies.
- **Compile time.** 274.8 seconds against greedy's 32.0 over the twelve files (8.6 times); ValueTracking 55.8 against 4.7, Verifier 81.6 against 5.8.

The target's sum is not met. The model prices a callee-saved register at its save and restore and trades it against stores and reloads in colder blocks: spills are about three times greedy's and saves half. With the saves counted, the third version is slightly below greedy in both orders, by 0.4% and 0.3%. Run time was not measured.

## The second version, bottom-up by loops (`STX_REGISTERS=loops`)

The owner, 2026-12-23, asked whether to rebuild the allocator bottom-up by loops, inner loops solved first with their register cost passed up: "Rebuild bottom-up". This section is the design, written before the code.

### Why the first version lost

On the twelve Clang files with LLVM's order, weighted by LLVM's estimated block frequencies, the first version left 7,378 spills and 21,616 reloads per entry against greedy's 2,685 and 9,261, and Clang built with it retired 1.32% more instructions than stock. It walks the values in line order and gives each value one register over its whole life, so a value read in a loop competes with everything else it lives beside, and the one that gives its register up is reloaded wherever it is read, inner loops included. Most of the excess is in the inner loops of two functions. In `DenseMap<...MemOpInfo>::moveFrom` (MachineScheduler.cpp, three nested loops) it reloads inside bb.15–23 and bb.36–44, where greedy reloads only at the exits; `FlattenAccessAndTypeLValue` (CGExpr.cpp) is the other. `APIntOps::pow` stores and reloads a loop-carried value every iteration. The worst values are carried around loops with several definitions joined at the header. Splitting those with SplitEditor's region interface failed the verifier ("defs don't dominate uses") in `Sema::ActOnFinishSwitchStmt`.

### The method

Hierarchical register allocation by loop nests, after Callahan and Koblenz, "Register allocation via hierarchical graph coloring" (PLDI 1991; also their patent US 5,530,866, which describes the same two passes). The function is cut into tiles. Each tile is solved before its parent and once (rule 4). A solved tile is a known cost to its parent: the parent may keep a value in another register or in memory around a solved tile, with the move, save or reload on the tile's edges, and never puts code inside it.

1. **Tiles.** The loop tree from MachineLoopInfo, with the function body as the root tile.
2. **Edges.** Every edge into or out of a tile gets a place for code that runs only on that edge.
3. **Pieces.** Each value gets one virtual register per tile it is used in. Copies on the tile's edges join the pieces.
4. **Bottom-up.** Each tile is allocated with every allocatable register its solved children leave, its own values only.
5. **Top-down, at the edges.** Where a parent's register for a value differs from its child's, the copy on the edge becomes a move, a save or a reload.

### Tiles and their edges

A tile is a loop of MachineLoopInfo. A loop is not a tile when its edges cannot be prepared: its header is an EH pad (an entering edge would be the unwind edge of a call, where code at the end of the block does not run), or one of its exit edges leads to a block that is also reached from outside the loop and the edge cannot be split. Such a loop joins its parent tile, its sub-loops can still be tiles, and it is counted (`flattened`). This is decided before anything changes.

Before any value is touched, the edges are prepared, every tile in the same post-order of the loop tree, which depends only on the program:

- An **exit edge** X→E into a block E that has a predecessor outside the loop is split with LLVM's `MachineBasicBlock::SplitCriticalEdge`. After that every exit edge ends in a block whose predecessors are all inside the loop, and the loop's exit copies go at the top of that block, after its labels. Code there runs only when control leaves the loop.
- An **entry edge** P→H from a block P with another successor is split the same way. After that the loop's entry copies go at the end of the entering block, before its terminators. If such an edge cannot be split (a jump table used elsewhere, a branch LLVM cannot analyze), the entry copies go at the end of P anyway. They are correct there, because the value they write is read only inside the loop, but they then also run on P's other paths. That is outside the loop, and it is counted (`entry_unsplit`).
- `SplitCriticalEdge` updates the live intervals, the slot indexes and the loop tree. The dominator tree is updated through a `MachineDomTreeUpdater`, and the new block's estimated frequency is set by `MachineBlockFrequencyInfo::onEdgeSplit`: the frequency of the edge it replaces. The new block belongs to the innermost loop that holds both ends of the edge. So an edge that leaves several loops at once gets one block outside all of them, and the exit copies of every level go there, inner level first.
- A new block whose copies all vanish is left with only a branch, and LLVM's branch folding after allocation removes it.

In this mode the pass changes the control flow graph. It no longer declares `setPreservesCFG` and keeps declaring only what it updates: live intervals, slot indexes, debug variables, live stacks, dominators, loops, block frequencies, the virtual register map and the register matrix. Greedy's edge bundles and spill placement are therefore computed again for any function greedy allocates after it.

### Pieces: one value per tile

Before anything is allocated, the copies the first version merges are merged (its step 1). Then the tiles are visited innermost first, in the same post-order. Every virtual register not yet owned by a tile is classified against tile T on the intervals as they stand:

- **Local to T:** no operand outside T and not live into T's header or into an exit block. It is owned by T.
- **Used in T and crossing its edge:** it has an operand in a block of T and is live into the header or into an exit block. Its operands inside T are renamed to a new virtual register of the same class, the **piece**, owned by T. On each entry edge where the value is live into the header, `piece = COPY value` is inserted. On each exit edge whose exit block it is live into, `value = COPY piece` is inserted. The value keeps its name outside T and is not live inside T any more.
- **Live through T and not used in it:** it is live into the header and has no operand in T. A **through-piece** is made the same way. It has no operands inside T, only the copies on T's edges, and it is owned by T's parent tile, because whether it keeps a register across T is the parent's question. A value that is not T's business stays out of T's allocation.

The copies an inner tile inserted are operands like any other when its parent is classified. So a value read only inside an inner loop is read by that loop's entry copy, which sits in its parent's block, and it becomes the parent's piece too. The piece a child already owns is never renamed again.

Every new register is recorded as split from the value's original register (`VirtRegMap::setIsSplitFromReg`, as LLVM's own split code does). So LLVM's spiller treats all the pieces of one value as siblings: they share one stack slot, a piece can be rematerialized from the original definition, a store of a value whose sibling already stored it is redundant, and a copy between two spilled siblings disappears. LiveDebugVariables is told of every split. The renamed value's interval and the piece's are computed again by LIS from the instructions.

**Values carried around a loop with several definitions** are the case that failed before, so they come first. Such a value, say pow's accumulator, is defined before the loop and again inside it, and the definitions meet at the header. Its piece in the loop is defined by the entry copy and by every definition inside the loop, and it is one register inside the loop. Its definitions join inside the tile, at the header, as before. The split never builds a region interval with SplitEditor. It renames every operand in the loop and puts copies only on edges, so it is correct by construction: every path into a loop crosses an entry edge that carries the entry copy of every value live into the header, and every path out crosses an exit edge that carries the exit copy of every value live into its exit block. pow and moveFrom are the first proofs. Generated loop nests with several definitions per carried value are the test.

After this every register is owned by exactly one tile. Its live range lies inside that tile's blocks, plus the copy points on that tile's own edges. A through-piece lies inside the child it crosses, plus that child's edges.

A value with lane-tracked sub-ranges (sub-register definitions on Arm64 tuples and some 32-bit patterns) is not split: a full copy would read lanes that are not live. If such a value is live into a header or an exit block of a tile, the function goes to greedy before anything changes (`left_lanes`).

### Bottom-up: allocate each tile with every register

Tiles are allocated innermost first, in the same post-order, and the root comes last. Each tile is one walk of the first version's rule (line-order queue, a free legal register preferring copy partners, giving up by the weighted count then the furthest read, a split into blocks, then LLVM's spiller), with these changes:

- **Only T's values.** The queue holds the registers T owns, and only they can give a register up. The values of T's descendants are assigned already and fixed in LiveRegMatrix. The values of its ancestors are not assigned yet. So T sees every allocatable register except where its solved children, fixed physical registers and call clobbers hold one. Registers made from T's values by splitting and spilling belong to T.
- **Partners ahead.** Among the free registers, a value prefers the one its copy partners hold, as before, and it also counts the unassigned copy partners for which that register is free over their whole interval. A value outside a loop then picks a register its through-piece can also keep across the loop, so both copies vanish.
- The first version's region-split study (`STX_REGISTERS_REGION`) is not used.

The spiller writes code only at the operands of the value it spills. A tile's values have operands only in the tile's own blocks and on its edges, so a parent's saves and reloads land on the edges of a solved child, never inside it. Each count after allocation checks this (`inside`, which must be 0): a spill-slot access inside a tile to a register owned by a tile outside it.

### The summary a solved tile passes up

For each solved tile:

- **Needs at entry:** the pieces live into its header, each with its register (or memory).
- **Needs at exit:** the pieces live into its exit blocks, each with its register.
- **Held:** the physical registers that its values or its descendants' values occupy somewhere inside it, per bank. A through-piece of the parent can keep a register across the tile only if that register is not held there and no call inside clobbers it.
- **Cost:** the spill and reload instructions inside its blocks, weighted by estimated frequency.

The parent does not see the summary as a separate graph. It sees the solved tile's live intervals in LiveRegMatrix, which are the exact form of the same facts: which register is taken where inside the tile, and which register each piece holds at each edge. The summary is printed per tile with `STX_REGISTERS_TRACE` and added up in the `STX-REGISTERS` line.

### Top-down: binding at the edges

The parent allocates its values around its solved children. For its piece of a value that a child also uses, it prefers the child's register at the edge: the copy is a partner weighted by the edge's estimated frequency. Then, at each copy on a child's edge:

| Parent's piece | Child's piece | Code on the edge |
|---|---|---|
| same register | same register | none: the rewriter deletes the identity copy |
| a register | another register | one move |
| memory | a register | a reload on the entry edge, a store on the exit edge (the spiller folds the copy) |
| a register | memory | a store on the entry edge, a reload on the exit edge |
| memory | memory | none: a copy between spilled siblings in one slot is deleted |

A through-piece that keeps no register across its tile is the last row but one: a store on entry and a reload on each exit. Where the loop never changes the value, the exit store is redundant, and LLVM's spiller removes it where it can see that the slot already holds the same sibling value. All of this code is on edges, never inside the tile.

### Legality and copies

LLVM still answers all legality: register classes, sub-registers, tied operands, reserved and fixed registers, the calling convention and register masks, through AllocationOrder, LiveRegMatrix and the spiller, exactly as in the first version. Copies still vanish when both sides share a register. That is the same-value merge before the pieces are made, and the identity copies the rewriter deletes after them.

### Where this departs from Callahan and Koblenz

- **Physical registers bottom-up.** They colour each tile with pseudo-registers bottom-up and bind physical registers top-down, so a parent's choice can rename a child's registers. Here each tile is given physical registers bottom-up, because LLVM's legality (classes, sub-registers, tuples, fixed registers, call clobbers) can only be answered for physical registers. The parent adapts to the child by preference, and a solved tile is never rebound (rule 4). So a move can stay on an edge where they would have renamed the child. It shows in the counted copies.
- **No reversal.** They let a child give a value up to memory when its transfer cost exceeds its benefit. Here a child is solved once and not revisited.
- **Loops only.** Their tiles are loops and conditionals. Here tiles are loops, as the owner specified.
- **No summary variables.** They pass a tile up as summary variables, one per pseudo-register its locals used, in a small conflict matrix. Here the parent reads the child's real live intervals through LiveRegMatrix.
- **The walk, not Chaitin.** They colour by simplify and select with Chaitin's spill cost. Here the colouring inside a tile is the first version's line-order walk with the weighted giving-up rule.
- **Edges.** They insert empty blocks so that every edge of a subtile connects it to its parent's blocks. Here critical edges are split, and an edge that leaves several loops at once keeps one block, outside all of them, for every level's copies.
- **The same as theirs:** values live through a tile and not used in it stay out of its allocation. Spill code goes on tile edges. A value can be in memory in the parent and in a register in a child, or the reverse.

### A function the second version does not take

Decided before anything changes, counted by reason, and allocated by greedy exactly as stock:

- the first version's reasons: not Arm64, inline assembly, a class without allocatable registers, more than 65,536 virtual registers;
- `left_lanes`: a value with lane-tracked sub-ranges live into a header or an exit block of a tile;
- `left_size`: tiles times virtual registers above 2^24, which bounds the classification work.

A function that runs out during the walk is abandoned to greedy and counted, as in the first version. Its edges stay split and its pieces stay made.

### What is counted, and how it is checked

With `STX_REGISTERS_STATS`, the `STX-REGISTERS` line adds tiles, flattened loops, edges split, entry edges left unsplit, pieces, through-pieces, copies inserted, `inside`, and the summed tile summaries. `STX-ALLOC` names a function allocated this way `loops`.

It is checked the same way as the first version: `-verify-machineinstrs` on every compile, the generated-programs test and the merge test, and generated loop nests whose carried values have several definitions under register pressure, checked against greedy's output, plain and with sanitizers. Two runs must give identical objects, and with `STX_REGISTERS` unset the compiler gives stock bytes. The tiles, the post-order, the classification, the copy order (by register number, then edge order) and every tie depend only on the program (rule 5).

### What it must show

On the twelve Clang files, weighted spills and reloads no higher than greedy's, reported by function, with moveFrom, FlattenAccessAndTypeLValue, pow and ActOnFinishSwitchStmt named. Only then is a reshaped Clang built and measured against stock.

### What the build added to the design

The code (scheduler/llvm/registers.cpp, commits 640aa9d and 843b77a) follows the design above and adds these details, each found on the twelve Clang files:

- **The original's interval stays.** The original register keeps its interval after the pieces take its operands, as SplitKit leaves it. LLVM's spiller reads it at every sibling to rematerialize and to merge equal stores. A piece's own copies join values at headers, so `VirtRegAuxInfo::isRematerializable` sees a phi and says no. The giving-up count therefore asks the original whether a value is a constant, and then counts only its reads. Without this, the destructor of `DenseMap<.., SmallVector<MemOpInfo>>` kept three constants in callee-saved registers and spilled three pointers across its inner loop.
- **Absorbed through-pieces.** A value live through a whole tile and unused in it was first counted as used, through its children's through-piece copies, and became the parent's piece. It is now one through-piece at the outermost loop it is not used in, and that through-piece absorbs the children's (2,969 absorbed).
- **Memory follows memory.** Before a value takes a free register, it is checked against its siblings: if siblings in a solved child already live in memory, the value's accesses to their shared slot can weigh more than everything else it does. Then it stays in memory too (Callahan and Koblenz's memory penalty), and the spiller deletes those accesses. This happened 71 times.
- **Partners one step on.** A child's piece also prefers the register its sibling tiles' pieces of the same value already hold, through the parent's unassigned piece. Without this, sibling loops chose different callee-saved registers for one value, and `MachineSchedulerBase::scheduleRegions` reloaded 1,215 visits per entry against greedy's 175.
- **Heaviest first inside a tile.** Inside a tile, values are taken by LLVM's spill weight, as greedy orders its queue, instead of in line order (`STX_REGISTERS_ORDER=line` keeps line order). This fixed `DenseMap<EnumDecl*, ..>::moveFrom` in SemaStmt.cpp (from +1,008 visits per entry over greedy to below it). It raised copies.
- **A solved value keeps its register when it shrinks.** A parent's spill can delete a copy that fed a child's piece. LLVM then shrinks the piece and asks the allocator to take it again. The first version re-queued it, and the parent spilled it inside the child (`inside` was 1 on the generated loop nests). The piece now gets its own register back over the smaller interval.
- **Edges and units.** Splitting an edge can rewrite the terminators of the block it leaves. The cached ranges of the physical register units on that edge (the flags, the new block's live-ins) are computed again. Dropping every unit's range instead crashed the verifier.
- **A value erased by a spill gives nothing up.** Spilling one value in a register's way can erase another as its snippet. A run crashed once on CGExpr.cpp because of this. The sanitized compiler found the same in MachineScheduler.cpp. This was fixed in both versions.

Tried and taken out, because they made the twelve files worse:

- Ordering each edge's copies (through-pieces first on entry, pieces first on exit): spills 4,712 and reloads 8,057 against 4,224 and 7,828.
- Pricing the definitions that write a sibling's unchanged value back as free stores: spills 3,770 but reloads 9,786.

### What it showed

Twelve Clang files with `-verify-machineinstrs`, weighted by LLVM's estimated block frequencies, in visits per entry (bootstrap/results/registers-loops-2026-12-23.txt):

| Order, allocator | Spills | Reloads | Sum | Copies | Static instructions |
|---|---|---|---|---|---|
| LLVM's, greedy | 2,684.7 | 9,261.0 | 11,945.7 | 244,258 | 383,253 |
| LLVM's, first version | 7,411.0 | 22,053.4 | 29,464.4 | 241,053 | 380,029 |
| LLVM's, by loops | 3,942.3 | 7,827.4 | 11,769.7 | 290,365 | 387,623 (+1.14%) |
| d, greedy | 2,361.3 | 8,663.2 | 11,024.5 | 244,884 | 383,332 |
| d, by loops | 3,951.6 | 7,841.0 | 11,792.6 | 292,987 | 387,557 |

- Every function was handled (none left to greedy, none abandoned). `inside` was 0, `flattened` 5, `entry_unsplit` 0 and `left_lanes` 0.
- The sanitized compiler gives the same counts. Two runs give identical objects. Without a switch the compiler gives stock bytes.
- The edge splits add 442 branch targets and 248 branch instructions (of 48,855).
- 236 functions write 290 callee-saved registers that greedy leaves alone.

The target is not met.

- Reloads are below greedy's in both orders, and the inner loops no longer reload: moveFrom went from 12,340 reloads to 3,100 (greedy 3,218).
- Spills are 47% above greedy's with LLVM's order and 67% above with order d. The excess is +1,399 visits per entry. Of that, +922 is `DenseMap<.., MemOpInfo>::moveFrom`, +100 is `APIntOps::pow` and +85 is FlattenAccessAndTypeLValue.
- What is left is no longer a parent's code inside a child. It is the choice inside one loop that contains calls: which values keep the ten callee-saved registers across the calls. Greedy splits a value around the calls by region (SpillPlacement over edge bundles) and keeps it in a register where it is used. Here a tile's value keeps one register over the whole tile or none: it gives the register up whole, or split into its blocks. So the loop saves temporaries that greedy keeps, which greedy does not have to do.
- Copies are 19% above greedy's, because the pieces' edge copies vanish only where the parent and the child agree on a register.

So run time was not measured.

## The first version, in line order (`STX_REGISTERS=own`), kept as history

### How it reads the order Priroda chose

The machine stage runs before allocation and moves the instructions into the order it chose. By the time the allocator runs, the order is the instructions themselves: their sequence in each block and the blocks in layout order, numbered by LLVM's slot indexes. The allocator walks that line. It reads no table from the machine stage. With the machine stage off it walks LLVM's order the same way, which is what lets the four versions below be compared.

### The allocation rule

One function at a time, in four steps.

**1. Copies whose two sides hold the same value merge.** A `COPY %d = %s` between two virtual registers, without sub-register indices, without lane-tracked sub-ranges on either side, and with a register class both fit (`constrainRegClass`), is checked segment by segment: wherever `%d` and `%s` are both live, `%d` must hold the value this copy defined and `%s` the value this copy read. If that holds, `%d` is renamed `%s`, the copy is deleted, kill flags on `%s` are cleared and its live interval is computed again by LIS. Merging never adds a live value at any point: where either was live, one register now serves. This is how a copy vanishes when Priroda's order left the two sides overlapping. LLVM's coalescer ran before the machine stage and cannot see that overlap. Copies are visited in line order. Merges that touch a register already merged in this function are taken in the same visit, because the check is made on the current intervals.

**2. Values are taken in line order.** The queue holds every virtual register LLVM's allocator would allocate, ordered by where its live interval begins in the line, then by register number. New values made by splitting or spilling join the queue at their own start, so they are taken before the walk moves on.

**3. A value takes a free legal register, preferring its copy partner's.** The legal registers are LLVM's `AllocationOrder` for the value: its class's allocation order without reserved registers (RegisterClassInfo puts callee-saved registers last), with the target's hints first. A register is free when `LiveRegMatrix::checkInterference` finds nothing over the whole interval: no other value, no fixed physical register unit, no call clobber. Among the free ones the value takes the one held by its copy partners with the largest weight, where each `COPY` between the value and a physical register, or a virtual register already assigned, weighs the estimated visits of its block. Without a partner it takes the first free register in the order. Equal weights keep the order.

**4. When none is free, the value whose giving up writes the fewest instructions, weighted by where they run, gives its register up; between equals, the one read furthest ahead.** A register is a candidate if everything in its way is virtual and may be spilled. Freeing it means every value in the way gives it up, so its count is the sum of theirs and its distance is the nearest next use among them. A value's count is taken before anything changes: none if it can move to another free register, one per block if it would be split into its blocks, else one per read and write of it. Each counts its block's estimated visits per entry to the function (LLVM's block frequency, in 1/256ths, at least one). The candidate with the smallest count is chosen, then the one read furthest ahead. If the incoming value's own count is smaller still, or equal and its next use further, it gives up instead. Ties keep incoming order: the value that held the register first keeps it.

- *Next use.* The first read of the value at or after the point where the incoming value begins, measured in instructions along the line. A read earlier in the line is still ahead if both it and the point are in a loop whose header the value is live into: its distance is from the point to the loop's last instruction plus from the loop's first instruction to the read. Any other read earlier in the line counts as wrapping the whole function.
- *Frequency.* Block frequency is a likelihood. It sets priority only (rule 7): it orders which value gives its register up, through the weighted count and, between values equal in count and distance, through the visits of the next use's block. It never permits anything LLVM forbids, and nothing is moved because of it.
- *Why the count comes first.* The design began with the furthest next use alone (`STX_REGISTERS_EVICT=distance` keeps that rule for a study). On the twelve Clang files with LLVM's order it left 1,040 spills and 3,932 reloads against greedy's 877 and 1,614. The reloads were concentrated in a few functions built around large switches: there a value read in nearly every case, such as an argument, is read far ahead in line order at every point, so it gave up its register first, and giving it up split it into one piece per block it is read in, each reloading at its block's entry (99 pieces for one value in `computeKnownBitsFromOperator`). Furthest-next-use is optimal when a reload is one instruction and the value then stays. Here giving up costs one reload per block, and the rule did not see that. With the count first, unweighted (`STX_REGISTERS_EVICT=count`), the same files gave 1,411 spills and 1,881 reloads and 2,895 fewer register moves than greedy, but weighted by LLVM's estimated block frequency the spills came to 43,862 and the reloads to 68,316 visits per entry, against greedy's 2,685 and 9,261: they landed in hot blocks. Weighting the count by visits (the default) gave 1,496 spills, 2,446 reloads and 3,176 fewer moves, weighted 7,411 and 22,053, with weighted copies 241,053 against greedy's 244,258. Static counts and estimated frequencies do not say what runs; that is measured separately.

A value that gives its register up is placed in this order of preference:

1. Another register that is free over its whole interval, without disturbing anything else.
2. If it lives in more than one block and has not been split, a split into one piece for each block with uses, as LLVM's SplitKit makes it (`splitSingleBlock` where `shouldSplitSingleBlock` agrees), and a remainder joining them. The pieces go back on the queue as new values. The remainder goes back marked to be spilled: it carries no instruction of its own, so a save after its definitions and a reload at the entry of the pieces that need it are all it costs.
3. Otherwise LLVM's inline spiller spills it: a save after each definition and a reload before each use, or a rematerialization or a folded memory operand where the spiller finds one.

Every step moves a value forward through *new → split → spilled*, and spilling leaves only values over one instruction, which LLVM marks unspillable. So the walk ends. A value that cannot be spilled and finds no candidate tries once to move each value in its way to another free register. If that fails too, the function is abandoned: every assignment is withdrawn and greedy allocates the function as it now stands, spill code and merged copies included. It never ends in an allocation error. The decision is not made before anything changes, as a dry run would make it: by then the spiller and the splitter may have changed the code. So an abandoned function is counted apart from the functions left to greedy before anything changed, with the instructions it kept from Priroda's spills and splits and the copies merged in it, and it never counts as Priroda's allocation: the study pass names it `abandoned`. On the twelve Clang files no function was abandoned.

### Values across blocks and through loops

A value has one live interval for the whole function, and one register for all of it unless it is split. LiveRegMatrix answers interference over the whole interval, so a value live across blocks or around a loop is checked everywhere it lives, and VirtRegRewriter puts the same register at every one of its instructions. No move on an edge is needed. A value live across a call can take only a register the call preserves, because the call's register mask interferes with every other one.

Splitting, when a value gives up its register, is at block granularity. The pieces are local to their blocks. The remainder lives on the stack across the blocks between them, so a value used before and after a loop it is not used in lives on the stack inside the loop.

### Spill and reload code

All of it is LLVM's own: `LiveRangeEdit` describes the change, `createInlineSpiller` writes saves, reloads, rematerializations and folded operands with the frame slots LiveStacks records, `SplitEditor` writes the copies between pieces, and `postOptimization` lets the spiller hoist and merge saves of sibling values and erases rematerialized definitions left dead, as greedy and basic do. LiveDebugVariables is told about every split. StackSlotColoring, the prologue and epilogue code that saves callee-saved registers, and the copy propagation after rewriting run as before.

### A function Priroda does not take

Decided before anything changes, and counted by reason:

- The target is not Arm64. The pipeline is then the stock one.
- The function has inline assembly. Its constraints can need several registers at one instruction and LLVM's last-chance recolouring.
- A virtual register's class has no allocatable register.
- The function has more than 65,536 virtual registers, which bounds the work per function.

Greedy allocates these, exactly as stock. A function abandoned during the walk is counted separately.

### What stays with LLVM in the first version

- **Legality.** Allocation orders, reserved registers, register classes and sub-register units, the calling convention through register masks and fixed physical registers, tied operands (two-address form is made before allocation), and live intervals.
- **The machinery of every change.** Spill and reload placement within a block (directly after a definition, directly before a use), rematerialization, folding of reloads into instructions, hoisting of saves, the copies a split inserts, stack slots and their colouring, and the rewrite to physical registers.
- **Callee-saved registers.** They come last in the order, as LLVM orders them. There is no cost for using one for the first time.
- **Splitting below the block.** No region splitting, no split around an instruction, no recolouring beyond one level.
- **Functions it does not take**, above.

### What is counted

With `STX_REGISTERS_STATS` set, on standard error and without changing the output:

- One `STX-REGISTERS` line per module: functions handled, functions left to greedy by reason, functions abandoned with what they kept, values taken, preferred registers taken, copies merged and refused (different values, class, lanes), and registers given up and how (moved, split, spilled).
- A study pass after allocation and before the rewrite, added only with the switch and whichever allocator ran: one `STX-ALLOC` line per function naming who allocated it (`own`, `greedy` or `abandoned`), its copies, spills and reloads counted as greedy counts them for its remarks, the same weighted by LLVM's estimated block frequency, and the callee-saved registers it writes, each of which costs a save and a restore. Greedy's own remarks are not written for functions it did not allocate, so this pass is the one count for both.
- `STX-MOVES`, the machine stage's move check, and `STX_REGISTERS_TRACE=<function>` for the decisions made in one function.

Callee-saved registers come last in the order and carry no first-use cost. On the twelve files 95 of 3,049 functions write 138 callee-saved registers that greedy did not.

### How it is checked

- `-verify-machineinstrs` on every function it handles. The verifier runs after the pass with the live intervals still present.
- A generated test: functions under register pressure, with calls, copies, sub-registers and loops, compiled by the private Clang with each allocator, run, and their output compared with greedy's.
- Determinism: the queue, the candidates and every tie are ordered by slot index, register number and allocation order. No address, hash order, clock or thread enters a choice (rule 5). Two runs give identical objects.
- With `STX_REGISTERS` unset the private compiler gives stock bytes.

### Measured as four versions

| Order | Allocator |
|---|---|
| stock | greedy |
| Priroda | greedy |
| stock | Priroda |
| Priroda | Priroda |

On the twelve Clang files of the earlier study: static instructions by kind, register moves, spills and reloads, the fraction of functions left to greedy, and the compile time. Only if the allocator does no worse than greedy statically is a reshaped Clang built and run against stock.
