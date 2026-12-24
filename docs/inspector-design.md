# Where does a change in cost become visible?

The macro inspector asks a question about an existing computation. Given one region and one proposed change, what wait could disappear, who would benefit and what would have to remain live for longer? It supplies facts to a human making a refactor. It runs on demand and leaves the program, compiler and build graph alone.

## Two layers

[Priroda](../priroda/README.md) encodes an ordered stream and returns costs. It has its own C++ library, two architecture budgets and a versioned image. It can answer many independent queries about one baseline. There is no CPU selector or candidate-order search.

This repository knows where the stream came from. Its frontends preserve source locations, operation and value identities, order, consumption, unresolved facts and the boundaries of the observation. The macro review connects a price to a particular load, decision, callable path or proposed edit. Costs flow from bodies into callers. Evidence about the surrounding computation, including a different decomposition, can change which question is useful.

## Function boundaries

Choose an entry-to-return path, a version of each surviving callee and an invocation contract. In the fixed-order model a call waits for earlier work to complete, charges its own term, then allows later work to begin. This is an accounting assumption. It has no equivalent guarantee about an out-of-order CPU. An unknown call carries a symbolic term. It can cancel from a difference only when its work and multiplicity are unchanged.

For example, if one helper becomes three units cheaper and a selected root invokes it four times, the root becomes twelve units cheaper. Shared subgraphs are counted by invocation, not by the number of distinct definitions. Reuse requires matching effects, argument class, ABI, return shape and selected path. A changed path, inlining decision, alias relation, argument-dependent cost or control flow can require a new observation. The inspector never assumes that a function's name is an adequate contract.

A single straight-line function can be observed directly. For a multi-block function the default observation is one block at a time. An explicit path can bind a whole function to one scenario. A loop contributes exactly the visits in that path. All incoming PHI values are read before the next group of definitions is assigned. The exporter checks control edges, not feasibility of the supplied inputs. Unresolved recursive edges remain opaque. A different path at each call requires separately identified invocation records.

## Why a load with a long latency might be irrelevant

A positive service has two local quantities, the extra delay that other work can hide and the time that can be recovered before other work becomes limiting. For one duration change, compare the path through its result with the strongest alternative. Multiply the exposed difference by the number of invocations from the chosen root. [The experiment on ASTWriter](clang.md) checks this against a fresh price of the whole translation unit.

Moving a call is a different operation. The encoder prices the join left behind and the cut made at the destination, then reports what must survive the move. A smaller time estimate may also have a larger live set. A change of representation or a second interacting move requires a new baseline.

## Region summaries

Under unlimited issue and fixed latencies, the delay from a bounded set of named inputs to named outputs is a max-plus matrix. Each row records the longest delay from every live input to an output. An independent zero input and a running completion output retain internal work. Composition adds delays along edges and takes the maximum at a join. The `geometry` command checks the resulting completion against a direct pass.

This summary preserves the specified boundary arrival times. Register pressure, alias constraints and finite issue require additional state. Equal finish times cannot identify interchangeable computations. The `context` command retains the operands, through values, downstream address and predicate uses, plus uncertainty observed around a smaller cut.

## Verification

Keep compiler elapsed time, compiler instructions, the cost of asking a question, generated program performance and static work separate. A 10% improvement in one column says nothing definitive about the others. Use output and semantic checks before measuring a source change. Keep cold extraction, encoding and warm use separate. Retain negative results, unavailable measurements and the reason for any refused comparisons.

The earlier combined research prototype is preserved in Git history at `fe4c794`. Its scheduling and compiler modification experiments are outside this release.
