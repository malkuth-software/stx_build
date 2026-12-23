# Scheduling from a live ready queue

[Ready](../include/stx_priroda/ready.hpp) is the streaming entry point in the Priroda dispatch library. A compiler supplies the instructions it can actually issue, and Priroda chooses the next one. The compiler then commits that instruction and exposes the next legal set. The [LLVM adapter](https://github.com/malkuth-software/stx_analysis/tree/main/scheduler) handles pre-allocation machine scheduling in Clang 23.1.7.

## How a possible delay influences the order

Imagine that a load feeds a multiply. A second multiply has all its inputs. Both would like the same execution slot. The fast clock says both are ready. The second clock says the load might take a little longer. If the first multiply has slack, Priroda can spend the slot on the independent one. If it has no slack, the possible delay cannot postpone it. When only one instruction is available, issue it and advance both clocks. No instruction waits for a hypothetical event.

Each row has a minimum service, optional extra transport time and optional demand at its output. A single reverse walk propagates the longest remaining dependency chain on each clock. An operation inherits the maximum downstream demand at a fork. At a join a consumer inherits the latest arrival from its inputs. Independent paths keep independent arrival dates. The second clock follows the same actual ordering as the first.

The initial minimum finish bound is the largest of the minimum critical path and the issue, memory and product capacities expressed in ticks. Each committed prefix may raise that bound. A candidate's slack is the positive difference between the bound and its earliest launch plus its minimum remaining chain. Both its extra priority and the penalty for depending on a late input are capped by that slack. A stall already absorbed by the whole stream does not penalize the next consumer again.

A new allocation above the common register budget adds a single tick of pressure to the hint, capped by the same slack. This cannot force an idle cycle. Priority follows earliest feasible launch, adjacency to an available machine group, less uncovered delay and longer remaining work. An exact tie retains the lower **incoming instruction index**. This is independent of the order in which the compiler happens to store its queue.

The bound describes an optimistic machine under the declared budget. It prevents padding from becoming a mandatory service charge. It gives no guarantee about the final schedule's speed, physical cache latency or global optimality.

## Register accounting

[Residency](../include/stx_priroda/residency.hpp) maintains separate integer and vector counts. The interface takes incoming values, a definition for each new value, the readers of each version, exports, and any known live-through count. An exported value keeps an outside reader. Values without a known class are tracked separately. The same information is already present in Priroda's smaller tape dispatcher. Its reader masks are bounded by tape width.

Here, each value stores how many distinct readers are left and the XOR of their incoming indices. When one reader remains, that XOR is its index. Credit it immediately with freeing the value. If A and B both read the same input, the one that actually issues first gives the credit to the other. There is no need to predict a final reader from source order. Multiple reads by the same instruction count once.

Every candidate has a small signed net change in each bank. Looking up that change is constant work. Committing one instruction updates only the values it reads. Total holding cost is measured in register-ticks on both clocks. Six occupied slots during two more ticks cost twelve more register-ticks. Slot count is still six. Accounting ends at the final launch, before any time spent outside this region.

Use one ledger per cursor. Call `reset` with the region size, an upper bound on both version count and use count, and any independent carried pressure. Describe the incoming order once, with each instruction's reads before its definitions. Call `retain` once per exported version, then `start` once. Use `opens_excess` to fill the candidate's pressure hint. After issuing the winner, call the ledger's `issue` with the same site and the cursor's `launched()` dates. IDs belong to one region, and only the owner of the legal queue may supply the issue sequence. Holding totals saturate if the storage-time product is too large.

## Calling contract

1. Keep one caller-owned array of `ReadyRow` per active region. Set the services. Pass a mutable span of its live prefix to `Ready`. The array must remain at a stable address until the cursor is destroyed. The constructor resets dates, validates the region and rejects invalid services before mutation.
2. Visit the dependency graph in reverse topological order. Call `follow(producer, consumer)` on each edge that conveys completion time. The compiler continues to enforce all the order constraints.
3. For each available candidate call `price`. Compare using `Priority::before`. Every ID must refer to a site in this region. The queue owner is responsible for membership and legality.
4. Call `issue` once for the winner. Pass the returned dates to `release` for each consumer on the same completion edges. Keep scheduling until the queue owner closes the region. Call `finish` to read both completion times.

The cursor allocates no storage and never owns a second graph. It works directly on a compiler frontier up to the encoder's site bound. The two budgets come from `stx_priroda::budget`. The earlier tape dispatcher and its compact 29-site representation remain available unchanged. See [the tests](../tests/ready.cpp) for the uncertain pair, independent fill, no-slack chain, group and pressure cases.
