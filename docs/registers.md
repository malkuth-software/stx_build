# Priroda assigns the registers on Arm64

The owner, 2026-12-23: "Yes, own registers". Priroda decides which value gets which register, which value gives its register up when none is free, where that value is saved and reloaded, and which copies vanish because both sides share a register. LLVM says what is legal. This page is the design of the first version. It is written before the code.

## Where it plugs in

LLVM 23 builds the optimized register allocation stage in `TargetPassConfig::addRegAssignAndRewriteOptimized`: the allocator, then `addPreRewrite`, then `VirtRegRewriter`. AArch64 adds its post-coalescer pass before that and calls the generic one. The private compiler already replaces three LLVM files through overlays ([the builder](../bootstrap/tools/compiler.py)). A fourth overlay, of `llvm/lib/CodeGen/TargetPassConfig.cpp`, changes that one function:

```text
Priroda's allocator            decides every function it handles, leaves the rest untouched
LLVM's greedy allocator        with a filter: allocates nothing in a function Priroda handled
addPreRewrite, VirtRegRewriter and everything after: unchanged
```

The two passes are added only when the target is Arm64 and `STX_REGISTERS=own` is set. Otherwise the overlay adds `createRegAllocPass(true)` exactly as LLVM does, so a build without the switch is the stock pipeline. The switch is read once, when the pipeline is built, and is off by default under the judges: a stage is on by default only once real programs built with it win.

Greedy keeps its usual position and all its inputs. Its filter (`RegAllocFilterFunc`, LLVM's own hook for allocating some registers in a separate pass) answers "not mine" for every virtual register of a function Priroda handled, so greedy's `hasVirtRegAlloc` returns at once and changes nothing. For a function Priroda did not handle, the filter answers "mine" for every register and greedy runs as it always does.

`-regalloc=` is not used. That option replaces greedy with one pass and gives nowhere to send a function back to. It also makes AArch64's `usingDefaultRegAlloc()` false, which drops its A57 floating-point balancing pass, so the pipeline after the allocator would change. The pass is registered with LLVM's pass registry under the name `priroda-regalloc`, so `-print-after`, `-stop-after` and the verifier name it.

The allocator is `scheduler/llvm/registers.cpp`, beside the machine stage, and links into the private Clang with the other components.

## How it reads the order Priroda chose

The machine stage runs before allocation and moves the instructions into the order it chose. By the time the allocator runs, the order is the instructions themselves: their sequence in each block and the blocks in layout order, numbered by LLVM's slot indexes. The allocator walks that line. It reads no table from the machine stage. With the machine stage off it walks LLVM's order the same way, which is what lets the four versions below be compared.

## The allocation rule

One function at a time, in four steps.

**1. Copies whose two sides hold the same value merge.** A `COPY %d = %s` between two virtual registers, without sub-register indices, without lane-tracked sub-ranges on either side, and with a register class both fit (`constrainRegClass`), is checked segment by segment: wherever `%d` and `%s` are both live, `%d` must hold the value this copy defined and `%s` the value this copy read. If that holds, `%d` is renamed `%s`, the copy is deleted, kill flags on `%s` are cleared and its live interval is computed again by LIS. Merging never adds a live value at any point: where either was live, one register now serves. This is how a copy vanishes when Priroda's order left the two sides overlapping. LLVM's coalescer ran before the machine stage and cannot see that overlap. Copies are visited in line order. Merges that touch a register already merged in this function are taken in the same visit, because the check is made on the current intervals.

**2. Values are taken in line order.** The queue holds every virtual register LLVM's allocator would allocate, ordered by where its live interval begins in the line, then by register number. New values made by splitting or spilling join the queue at their own start, so they are taken before the walk moves on.

**3. A value takes a free legal register, preferring its copy partner's.** The legal registers are LLVM's `AllocationOrder` for the value: its class's allocation order without reserved registers (RegisterClassInfo puts callee-saved registers last), with the target's hints first. A register is free when `LiveRegMatrix::checkInterference` finds nothing over the whole interval: no other value, no fixed physical register unit, no call clobber. Among the free ones the value takes the one held by its copy partners with the largest weight, where each `COPY` between the value and a physical register, or a virtual register already assigned, weighs the estimated visits of its block. Without a partner it takes the first free register in the order. Equal weights keep the order.

**4. When none is free, the value whose next use is furthest ahead gives its register up.** A register is a candidate if everything in its way is virtual and may be spilled. Freeing it means every value in the way gives it up, so its distance is the nearest next use among them. The candidate with the furthest distance is chosen. If the incoming value's own next use is further still, it gives up instead. Ties keep incoming order: the value that held the register first keeps it, so the incoming value gives up.

- *Next use.* The first read of the value at or after the point where the incoming value begins, measured in instructions along the line. A read earlier in the line is still ahead if both it and the point are in a loop whose header the value is live into: its distance is from the point to the loop's last instruction plus from the loop's first instruction to the read. Any other read earlier in the line counts as wrapping the whole function.
- *Frequency.* Block frequency is a likelihood. It sets priority only (rule 7): between two values whose next uses are equally far, the one whose next use lies in the block with fewer estimated visits gives up. It never makes a value give up a register it would otherwise keep, and never permits anything LLVM forbids.

A value that gives its register up is placed in this order of preference:

1. Another register that is free over its whole interval, without disturbing anything else.
2. If it lives in more than one block and has not been split, a split into one piece for each block with uses, as LLVM's SplitKit makes it (`splitSingleBlock` where `shouldSplitSingleBlock` agrees), and a remainder joining them. The pieces go back on the queue as new values. The remainder goes back marked to be spilled: it carries no instruction of its own, so a save after its definitions and a reload at the entry of the pieces that need it are all it costs.
3. Otherwise LLVM's inline spiller spills it: a save after each definition and a reload before each use, or a rematerialization or a folded memory operand where the spiller finds one.

Every step moves a value forward through *new → split → spilled*, and spilling leaves only values over one instruction, which LLVM marks unspillable. So the walk ends. A value that cannot be spilled and finds no candidate tries once to move each value in its way to another free register. If that fails too, the function is abandoned: every assignment is withdrawn and greedy allocates the function as it now stands, spill code included. That is counted. It never ends in an allocation error.

## Values across blocks and through loops

A value has one live interval for the whole function, and one register for all of it unless it is split. LiveRegMatrix answers interference over the whole interval, so a value live across blocks or around a loop is checked everywhere it lives, and VirtRegRewriter puts the same register at every one of its instructions. No move on an edge is needed. A value live across a call can take only a register the call preserves, because the call's register mask interferes with every other one.

Splitting, when a value gives up its register, is at block granularity. The pieces are local to their blocks. The remainder lives on the stack across the blocks between them, so a value used before and after a loop it is not used in lives on the stack inside the loop.

## Spill and reload code

All of it is LLVM's own: `LiveRangeEdit` describes the change, `createInlineSpiller` writes saves, reloads, rematerializations and folded operands with the frame slots LiveStacks records, `SplitEditor` writes the copies between pieces, and `postOptimization` lets the spiller hoist and merge saves of sibling values and erases rematerialized definitions left dead, as greedy and basic do. LiveDebugVariables is told about every split. StackSlotColoring, the prologue and epilogue code that saves callee-saved registers, and the copy propagation after rewriting run as before.

## A function Priroda does not take

Decided before anything changes, and counted by reason:

- The target is not Arm64. The pipeline is then the stock one.
- The function has inline assembly. Its constraints can need several registers at one instruction and LLVM's last-chance recolouring.
- A virtual register's class has no allocatable register.
- The function has more than 65,536 virtual registers, which bounds the work per function.

Greedy allocates these, exactly as stock. A function abandoned during the walk is counted separately.

## What stays with LLVM in the first version

- **Legality.** Allocation orders, reserved registers, register classes and sub-register units, the calling convention through register masks and fixed physical registers, tied operands (two-address form is made before allocation), and live intervals.
- **The machinery of every change.** Spill and reload placement within a block (directly after a definition, directly before a use), rematerialization, folding of reloads into instructions, hoisting of saves, the copies a split inserts, stack slots and their colouring, and the rewrite to physical registers.
- **Callee-saved registers.** They come last in the order, as LLVM orders them. There is no cost for using one for the first time.
- **Splitting below the block.** No region splitting, no split around an instruction, no recolouring beyond one level.
- **Functions it does not take**, above.

## What is counted

For each compiler run, a line on standard error when `STX_REGISTERS_STATS` is set: functions handled, functions left to greedy by reason, functions abandoned, values assigned, copies merged, registers given up and how (moved, split, spilled), and preferred registers taken. The study line leaves the output alone. LLVM's own `-Rpass-missed=regalloc` remarks count copies, spills and reloads the same way for both allocators.

## How it is checked

- `-verify-machineinstrs` on every function it handles. The verifier runs after the pass with the live intervals still present.
- A generated test: functions under register pressure, with calls, copies, sub-registers and loops, compiled by the private Clang with each allocator, run, and their output compared with greedy's.
- Determinism: the queue, the candidates and every tie are ordered by slot index, register number and allocation order. No address, hash order, clock or thread enters a choice (rule 5). Two runs give identical objects.
- With `STX_REGISTERS` unset the private compiler gives stock bytes.

## Measured as four versions

| Order | Allocator |
|---|---|
| stock | greedy |
| Priroda | greedy |
| stock | Priroda |
| Priroda | Priroda |

On the twelve Clang files of the earlier study: static instructions by kind, register moves, spills and reloads, the fraction of functions left to greedy, and the compile time. Only if the allocator does no worse than greedy statically is a reshaped Clang built and run against stock.
