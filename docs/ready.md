# Scheduling from a live ready queue

[Ready](../include/stx_priroda/ready.hpp) is the streaming entry point in the Priroda dispatch library. A compiler supplies the instructions it can actually issue, and Priroda chooses the next one. The compiler then commits that instruction and exposes the next legal set. The [LLVM adapter](https://github.com/malkuth-software/stx_analysis/tree/main/scheduler) handles pre-allocation machine scheduling in Clang 23.1.7.

## How a possible delay influences the order

Imagine that a load feeds a multiply. A second multiply has all its inputs. Both would like the same execution slot. The fast clock says both are ready. The second clock says the load might take a little longer. If the first multiply has slack, Priroda can spend the slot on the independent one. If it has no slack, the possible delay cannot postpone it. When only one instruction is available, issue it and advance both clocks. No instruction waits for a hypothetical event.

Each row has a minimum service, optional extra transport time and optional demand at its output. A single reverse walk propagates the longest remaining dependency chain on each clock. An operation inherits the maximum downstream demand at a fork. At a join a consumer inherits the latest arrival from its inputs. Independent paths keep independent arrival dates. The second clock follows the same actual ordering as the first.

The initial minimum finish bound is the largest of the minimum critical path and the issue, memory and product capacities expressed in ticks. Each committed prefix may raise that bound. A candidate's slack is the positive difference between the bound and its earliest launch plus its minimum remaining chain. Both its extra priority and the penalty for depending on a late input are capped by that slack. A stall already absorbed by the whole stream does not penalize the next consumer again.

The caller can indicate a concrete increase in register pressure beyond the available set and adjacency to the previous member of a machine cluster. Among otherwise comparable choices the order favors the earlier feasible launch, less uncovered delay and the longer remaining chain. An exact tie retains the lower **incoming instruction index**. This is independent of the order in which the compiler happens to store its queue.

The bound describes an optimistic machine under the declared budget. It prevents padding from becoming a mandatory service charge. It gives no guarantee about the final schedule's speed, physical cache latency or global optimality.

## Calling contract

1. Keep one caller-owned array of `ReadyRow` per active region. Set the services. Pass a mutable span of its live prefix to `Ready`. The array must remain at a stable address until the cursor is destroyed. The constructor resets dates, validates the region and rejects invalid services before mutation.
2. Visit the dependency graph in reverse topological order. Call `follow(producer, consumer)` on each edge that conveys completion time. The compiler continues to enforce all the order constraints.
3. For each available candidate call `price`. Compare using `Priority::before`. Every ID must refer to a site in this region. The queue owner is responsible for membership and legality.
4. Call `issue` once for the winner. Pass the returned dates to `release` for each consumer on the same completion edges. Keep scheduling until the queue owner closes the region. Call `finish` to read both completion times.

The cursor allocates no storage and never owns a second graph. It works directly on a compiler frontier up to the encoder's site bound. The two budgets come from `stx_priroda::budget`. The earlier tape dispatcher and its compact 29-site representation remain available unchanged. See [the tests](../tests/ready.cpp) for the uncertain pair, independent fill, no-slack chain, group and pressure cases.
