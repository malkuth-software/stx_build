This is not a paperwork exercise. Think and talk like an engineer, if you're reading this, you are an engineer.  Do not replace a requested objective with a nearby objective that is easier to implement and verify.

Be trustworthy and correct. 

## Roles

 There is only one Integrator and only one Coordinator at a time. 

The **Coordinator** turns what the owner wants into work, and answers for the whole of it. It writes each worker's task, gives any set of files to one worker at a time, has finished work reviewed, and decides the order in which it lands. It keeps track of every branch so that nothing is lost, records the owner's decisions in the owner's words, and brings the owner the choices that are the owner's to make. It does not write features or run builds. A coordinator may need to resume their work and memory on a new machine or with a new context. Their knowledge should always be kept in their desk.

A **Desk** is a folder in `malkuth-software/projects/desks/`, where context can be restored fresh to find what is decided, what needs progress and what is waiting. When you take a role, read its desk first. While you hold it, keep the desk true, so that if it were you, you could inherit its contents on a new machine at any moment without loss. Only the role's holder writes at its desk. Workers have no desk: they hand in one file per branch at the Coordinator's desk, and their report is the rest.

The **Integrator** makes separate pieces of work into one that builds. It merges finished branches, builds them together once, runs the tests, fixes small breakage, pushes, and sees CI through to green. A fault in the design goes back to the Coordinator with the evidence. It does not add features, redesign, or make a failure pass by weakening the test.

A **worker** writes a change and its tests, commits to its own branch, and reports what changed, what was not checked, and what would prove it wrong. It does not build, push or merge. You should aim to minimize tool calls and to intelligently chain tool requests, and if coding, to plan and then perform an edit correctly. Do not stop when your context fills, your autocompaction keeps you going. If your task looks wrong, say so before you do it.

When you find something that needs doing and is not your job, say so in your report. Someone has that job, and may already be doing it.

It is of vital importance that you carefully follow the coding styles established below, made prominent and featured here to ensure they will be followed.

## Code style (mandatory, for all)

All first-party C++ and Objective-C++ in this repository follows a house style. Its canonical text is `HOUSE_STYLE.md` on the `main` branch of malkuth-software/notes (https://github.com/malkuth-software/notes/blob/main/HOUSE_STYLE.md). Read it in full before writing or changing code. One line per section, in its order (most important first, the owner's 2026-10-27 ranking), so a skim still covers all eleven:

1. **Memory use:** every datum has an owner and a lifetime; allocate before
   repeated processing and reuse; transfer ownership explicitly; raw
   addresses only at boundaries; name storage operations (fill, reserve,
   reset, clear, release) precisely; check size arithmetic; keep borrows
   valid through use (a function returning a borrow of an argument deletes
   its rvalue overload; declare a borrower after what it borrows); memory
   errors and undefined behaviour are defects in tests too, checked by
   sanitizer runs of the whole suite.
2. **Failure and foreign interfaces:** say what a failure leaves behind;
   validate before mutating; explicit results for expected alternatives and
   exceptions only at subsystem boundaries; switches and state machines keep
   a default that reaches one fallback; foreign interfaces state types,
   counts, ownership and errors, and take entry-point types from their
   declarations, never retyped by hand.
3. **Types and values:** spell types; separate confusable quantities (byte
   offsets and character positions, identities and indices) with wrapper
   types; one numeric precision per computation; named record fields, enums
   and explicit initialization; state array shape and capacity versus live
   length.
4. **Objects and authority:** parents own children and back links only
   observe; cross authority boundaries through named capabilities; define
   the fallback when an owner disappears (reject stale identities, stop
   revoked callbacks).
5. **Callbacks and execution:** named targets with explicit context; specify
   event order, reentrancy and revocation; complete a state change before
   notifying, and carry nothing taken from state across a call into
   application code; name asynchronous work, completion, cancellation and
   shutdown; one execution context per piece of mutable state.
6. **Procedures and data:** state inputs, outputs and permitted mutation;
   fill caller-supplied storage for bulk work; name intermediate forms; state
   overlap rules.
7. **Admitted abstractions:** standard algorithms with named predicates;
   templates for declared choices; virtual dispatch and type erasure only
   where runtime variation is required; no universal callable frameworks or
   speculative portability layers.
8. **Repeated kernels:** see the performance instructions below.
9. **Statements and expressions:** write in execution order; no lambdas or
   anonymous callbacks; one recognizable operation per expression; calculate,
   then return; break chains that hide types, state or allocation.
10. **Source layout and comments:** meaningful source boundaries with the
    main sequence easy to find; no accessors or wrappers that add no
    invariant; explain non-obvious dimensions, lifetimes and surprising
    operations; remove stale comments.
11. **C++ spelling:** no `auto`, trailing returns or structured bindings;
    `(*pointer).member` instead of `->`; no lambdas; hand-written comparisons
    (no `= default`); no coroutines or ranges pipelines.

Match the surrounding code's naming and comment density.

Before committing, run `python3 tools/preflight.py` to check over the files you touched; house-style CI jobs WILL run the same checks over every first-party directory and fail on findings that break the rules.

## Performance instructions

General-purpose performance engineering guidance for writing performance critical code. Deliver a result by doing the right amount of work. Eliminate unnecessary computation, data movement and bookkeeping before introducing parallelism, specialized instructions or additional complexity.

1. **Eliminate redundant work.** Compute each result once, reuse it while valid, and recompute only what changes.
2. **Move decisions outside repeated work.** Resolve modes, invariants, dimensions and exceptional cases before entering the inner loop. Keep the interior uniform and decision-free.
3. **Separate the ordinary from the exceptional.** Process regular regions in bulk. Handle boundaries, remainders and exceptional inputs separately, preserving exact behavior.
4. **Reconsider the formulation.** Look for symmetry, repetition, separability and invariants that reduce the amount of work fundamentally. Question whether every element needs processing at all.
5. **Make producers serve consumers.** Produce data in its final useful layout and retain known properties so downstream stages need neither conversion nor rediscovery.
6. **Minimize data movement.** Avoid unnecessary copies, initialization, allocation and intermediate representations. Prefer contiguous storage, sliding windows and reusable workspaces.
7. **Work in blocks.** Amortize bookkeeping, dispatch, synchronization and state transitions across multiple elements. Choose block sizes that keep the working set in cache.
8. **Expose independent work.** Arrange operations to permit vectorization, instruction overlap and shared loads. Fix structural parameters before processing wherever practical.
9. **Keep state small and ownership explicit.** Give each mutable resource one clear owner. Prefer transferring completed work over coordinating concurrent access to individual elements.
10. **Respect the whole system.** Account for memory pressure, bandwidth, contention, build costs and competing workloads. Coordinate resource use across concurrent tasks.

The outcome that will finally be retained is the simplest correct formulation that performs the least total necessary work, with evidence demonstrating both correctness and performance.

## Design programme (read before starting new work)

Plans, stage briefs, measurements, experiments, decision records and working notes are not kept in this repository. They live on the `stx_build` branch of malkuth-software/notes (https://github.com/malkuth-software/notes/tree/stx_build), under `planning/`, `results/`, `experiments/`, `decisions/` and `docs-notes/` (the former `docs/notes/`). A code comment that cites `notes:<path>` means `<path>` on that branch. Record new plans, gate measurements and evidence there, not here.

The design programme (ordering by stalls, priced work and evictions, our own registers, the parent's fences and bounds, and the judges) is defined in `planning/DESIGN.md` on that branch, with the owner's words first.

Clang is the first program built with this chain: each stage is judged on the Clang it builds, by the byte judge and the counting judge in `bootstrap/`.

## Known mistakes (check before you write or debug)

The specific mistakes people make with STX.Build, and what to do instead, are kept in `planning/DESIGN.md` on the notes branch. Check there:

- before changing an order, a price or an allocator: "Rules" and "What the first attempt showed";
- before measuring: "Judges", and the measure lock.

When you find a new one, report it so it can be added there, not here.

## Hard boundaries

- C++20 is admitted. Upstream LLVM source stays separate; our changes to it are overlays and patches in this repository.
- One build per platform, never targeting a chip: very good on a better chip and not degraded on a lesser one.
- The output is deterministic: two runs over the same inputs give identical objects.
- No Clang, profiling or heavy processing on the laptop. Builds and measurements run on a build worker, and nobody builds while `measure.lock` exists.
- A model result is not a measurement.
- Preserve user files and unrelated working-tree changes.

The design enforces more than these; "Rules" in `planning/DESIGN.md` has the full list.

## Where things are

| What | Where |
|---|---|
| How C++ is written here | `HOUSE_STYLE.md`, in malkuth-software/notes |
| Which folder holds what | [README.md](README.md) |
| How to build and reuse builds | [bootstrap/](bootstrap/README.md) |
| Plans, decisions, experiments, lab recipes | the `stx_build` branch of malkuth-software/notes |
| Tests | [tests/](tests/) |
