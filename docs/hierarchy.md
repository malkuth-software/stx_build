# From one window to a caller

The unit of reuse is a **priced version of a function on a specified path**. A parent sees the return type, input banks, effect contract, service charge and storage requirements. Its child may represent many nested calls. Use the [C++ API](../include/stx_priroda/hierarchy.hpp) through `STX::stx_priroda_hierarchy` or the installed `stx-hierarchy` command.

## Check a shared child

Use a fresh output name. The [example](../examples/nested.flow) is a four-level call graph with five definitions and eleven invocations. The leaf runs four times.

```sh
stx-hierarchy arm64 examples/nested.flow --verify --save selected.dna
stx-hierarchy x86_64 examples/nested.flow --body 4 --verify --frames
stx-priroda inspect selected.dna
stx-priroda ticker selected.dna all
stx-priroda query selected.dna 4 extend 0 3 7
```

The root drops from 137 to 103 units on Arm64 and 101 on x86-64. The leaf costs 17 before scheduling and 12 after. Its four visits save 20 units. Moving the call in the left parent saves another seven or eight per visit, twice. The root itself stays in order. Adding seven units to the final leaf operation in the saved image adds 28 at the root. Both selected schedules match the independent lower bounds on time and the five live integer values.

The command emits one JSON record per definition. `--body N` filters reporting and verification, leaving the whole module available to the solver and saved image. `--verify` independently expands the original and selected versions. It checks elapsed time, exposed and terminal wait, visits and nested peaks. Verification refuses over four million operations or invocations per root. The solver itself does not expand call trees. A write failure can leave a partial image. Check the process exit status before consuming output.

## One sweep over versions

A [flow](format.md) lists each child before any caller. A shared definition is solved once. The algorithm uses an explicit topological pass, so a chain of 5,000 calls needs no recursive C++ solver stack. Mutual recursion requires a finite path or bound for an exact invocation price. The [inspector](https://github.com/malkuth-software/stx_analysis/blob/main/docs/recursive.md) can instead account for a measured recursive component using observed counts. It keeps uncertain calls and branches visible.

Each parent first substitutes selected child prices. Calls drain the clock and take their own interval. Thus a child finishing five units earlier saves five on each unchanged call site. This equality would need revision for a model with overlap across calls.

1. **Within a region**, carry input arrival times, other resident values, last uses and downstream demand into windows of up to 29 sites. Keep calls in place for this pass.
2. **Between regions**, contract consecutive dependent runs of up to 29 operations and individual calls. Schedule up to 29 groups at a time. Retain data dependencies, store ordering and call effects. The estimated duration of a group sets its priority. No synthetic register stands in for its multiple outputs.
3. **Around a call**, apply the same [dispatcher](dispatch.md) to windows containing both ordinary operations and movable calls. Every candidate is expanded, renamed and repriced as a complete function. The original body remains available.

Each pass proposes one layout. Adoption requires a strict improvement with no regression in the selected objectives. A rejected pass leaves the preceding order intact. Cuts, opaque operations, branch boundaries, markers and fixed calls stay fixed. An ordered call can cross independent arithmetic only. An independent call needs a stronger promise from the producer. Loads and stores retain all modeled conflicts. The graph cannot prove that a C++ expression is free of traps, aliasing, exceptions, synchronization or observable changes in diagnostic order. Every record therefore says `semantic_permission: false`.

`order[new_position]` gives the original site ID, or an empty array denotes identity. `bindings` use the new positions. Read the adjacent differences between `before`, `inherited`, `micro`, `groups` and `after`. Count a root's saving either as its total difference or as the sum of each definition's `inherited − after` times visits. Adding inclusive parent and child differences counts work twice. `own_before` and `own_after` exclude the bound children's execution but retain call overhead.

Additional profile guidance is optional. With `--guide`, stdin carries one newline-terminated decimal triple `body site delay` per external call, sorted by body. A positive estimate up to 1,048,576 affects priority alone. Duplicate, misplaced, out-of-range and unbound estimates fail. Hidden work stays hidden and prevents a certificate.

## What can be proved

[The bound](../src/bounds.cpp) removes exclusive call intervals, charges each child lower bound at every occurrence and relaxes dependencies incident on calls. Between fixed drains, compute a remaining dependence length from each ordinary operation. If m operations with remaining length at least Q share a resource of capacity c, at least one starts no earlier than floor((m−1)/c). Its completion requires Q more units. Take the maximum over thresholds and resources. Add disjoint fixed regions and the exclusive calls. At fixed boundaries, count unavoidable live values. At a fixed call include the carried values and child lower peak. For movable calls only the child peak is unconditional.

A known, in-budget result reaching the time bound earns `finish_certified`. Equality on both live banks also earns `joint_certified`. These apply to this model and contract. A gap can mean a loose bound or a missed opportunity. Neither recursive composition nor a good empirical recovery rate guarantees the global minimum.

## Exact saves at fixed call boundaries

The ordinary policy requires the selected peak to fit without any extra storage. The optional `--frames` policy allows saving parent values at a call and restoring them upon return. Each pair adds one store and one load. It accepts a change only when time, the unbacked peaks and both pair counts never rise, with at least one improving. Every active frame must fit locally. Unknown banks, opaque calls and a local overflow prevent a complete price. The JSON exposes `frames_before` and `frames_after`. Incomplete counts are null. The raw peak and the ordinary certificates stay unchanged in meaning.

For one bank let K be capacity, L the parent values live across a call and P the child's peak with all ancestors excluded and no saves inside it. The returned value does not exist during the call. Add this many pairs at the edge, plus the pairs already charged inside the child.

```text
edge_pairs = max(0, L − max(0, K − P))
```

Here is why a single expression suffices. Fix an order, a bank, unit prices and distinct storage for each live identity. A parent can save any of its own L values at the edge. Unsaved values stay resident until return. Let F(b) be the minimum pairs inside the child given b available slots.

- With enough capacity for every local frame, F(b) is zero from P onward. Below P, adding one slot reduces F by at least one. For a leaf this statement is vacuous because local overflow is excluded.
- For a call with s saves, the contribution is s + F(b − L + s). Until the child reaches P, adding an admissible save cannot increase this sum. Beyond P each extra save costs one. The first sufficient s, or all L if insufficient, is therefore optimal.
- Substituting s yields the expression above plus F(b). For the parent, below its unbacked peak at least one edge still has a deficit. Giving that edge one more slot reduces its own term or its child term by at least one. All other terms are nonincreasing. This proves the induction.

Each bank needs one sum and one peak per body. [The test reference](../tests/frame_oracle.hpp) independently rebuilds lifetimes and tries all admissible save counts at every available capacity. The result covers this boundary policy only. A physical register allocator can exploit aliasing, rematerialization, register classes, callee-save conventions and different spill placement. The model leaves those outside its contract. Pair counts stay separate from elapsed time so a caller can apply its own explicit transport assumptions.

See the [two populations and measured outcomes](hierarchy-results.md).
