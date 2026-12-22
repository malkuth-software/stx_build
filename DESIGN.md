# The cost carried between calls

The Priroda cost encoder prices an existing order. The user moves an anchor. The encoder answers what the move costs. An optional, separately linked [dispatch component](docs/dispatch.md) can propose a permutation inside one branchless scene. It keeps the source and input tape intact. Neither runs during ordinary compilation.

## What gets encoded

A site has an identity, a service class, an elapsed charge, named incoming values, a result bank and effects. An anchor drains prior work and holds the following work until completion. Each surviving call uses an explicitly priced body version. An unresolved call is an opaque boundary. No constant inferred from a declaration is silently substituted. The fixed cost is conditional on the selected path, argument class, effects and accounting contract. Inlining or changed work requires a fresh encoding of that part.

The large-scale inspector owns the interpretation of the evidence. It can identify a useful refactoring, lower its changed part again and compare the two prices. The micro engine provides transform, transport, control, pressure and wait facts. A cheaper price is never permission to move code.

## Removing a boundary and adding a boundary

Between two drains, encode an ordered stream as a precedence graph. Each operation waits on its operands, earlier unresolved control and relevant memory effects. Issue order and the two architecture budgets contribute fixed separation edges. There is no candidate order to search for.

At every gap keep P, the finish of the isolated prefix, and S, the duration of the isolated suffix. Forward earliest times give P. A reverse pass gives S because every later start follows the first start in that suffix. A drain makes earlier arrivals irrelevant except through the single completion date and surviving value identities.

For each removable call between pieces A and B, temporarily erase the drain and compute the joined transfer over A and B. Store the joined total and its prefix and suffix costs at the interior gaps. Each operation occurs in its original piece and in at most two neighboring joins. This costs linear work and storage in the stream and its edges.

Moving the call to a disjoint piece C replaces A and B by their join and C by its prefix and suffix. The call's internal cost is reused. If the destination is inside A or B, split the joined piece instead. Both prices require a fixed number of table lookups even if the move crosses thousands of operations. The data checks are separate. Pass-through registers still occupy storage, and alias, control and effect restrictions can forbid the move.

The extra latency-replacement index takes a range maximum over edges that bypass each operation. This adds O((N+E) log N) worst-case preprocessing, separate from the linear sweeps. The replacement price is the maximum of the new path through the operation and the best unaffected path. It works for shortening as well as lengthening a positive duration. Register peaks use a separate sparse table over blocks of 32 gaps. Each range looks at the two partial ends and the maximum over complete blocks. Argument last-use events divide a proposed move into ranges with uniform pressure corrections.

## Scope

The model prices exposed waits in a stated order, with no speculative branch outcome or runtime cache claim. A fixed invocation is a reusable term in its caller. A different body or input contract, recursion, opaque effects and alternative control paths have to be represented explicitly. Independent compiler and build costs stay separate from the costs of the generated program.
