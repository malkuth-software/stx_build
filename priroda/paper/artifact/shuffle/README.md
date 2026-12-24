# The original shuffleboard experiment

This is the question that preceded the one-million-graph study. Could LLVM recover a deliberately poor order on a little graph with **ten million valid permutations**, even though we already knew an order that met independent lower bounds?

## What is being compared

1. **Compiler pass on the ordinary lowering.** Use the [original program](input/scene.cpp), preserving the host's default target. Clang can fuse or fold operations. Examine the actual machine instructions immediately on either side of pre-allocation scheduling. Separately stop and resume with llc. Do not equate this instruction count with the 19 operations of the next experiment.
2. **Equal symbolic work.** Expand the two Arm multiply-add pairs or the x86-64 memory-source multiply in pre-allocation MIR. This is a deliberate control. Check that LLVM's result is a permutation of the same 19 named operations. Drop copies and bookkeeping, remap the identities, then charge the order with the same model as the input and Priroda. This measures order under that model. It is not a wall-clock measurement or a judgment about whether to fuse instructions.
3. **Blind input to the rule.** Give the released dispatcher only [the shuffled graph](input/scene.flow). Keep the [reference](../../../examples/shuffleboard/reference.flow) separate. The developers knew this example while designing the rule. The later [held-out study](../../../docs/dispatch-results.md) is the distinct test of generalization.

The source order comes from taking the reference and repeatedly choosing among ready operations in reference order. The seeded 32-bit xorshift recurrence uses left 13, right 17 and left 5, masking after each step. Select the zero-based index floor(state × ready count / 2³²). The seed was 10,000,000. This samples legal continuations and need not give every complete ordering equal probability.

The number of orders is established independently from the edges. [proof.py](proof.py) counts prefixes by completed set and peak liveness. It traverses 249 sets and 696 transitions. The cost of asking the dispatcher excludes this one-time counting check. The independent clock replay checks every site in the input and projected LLVM order, as well as the dispatcher's final price. Each new destination replaces only files in its own work directory.

## Replay

Use a trusted macOS Arm64 or Linux x86-64 build worker, a release build of Priroda, Python 3.11+, matching Clang and LLVM utilities and a fresh directory. From the repository root run the following commands.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target stx-dispatch stx-priroda -j 2
export PATH="$PWD/build:$PATH"
cd paper/artifact/shuffle
sh replay.sh "$PWD/replay-output"
python3 -B proof.py "$PWD/replay-output"
python3 -B check.py
```

The first two commands in the artifact directory reproduce the local target, keeping private pass dumps and build files in the supplied directory. Use the last command on its own to check both archived targets without LLVM. The evidence includes the two archived [Arm64](../data/shuffle/arm64/summary.json) and [x86-64](../data/shuffle/x86_64/summary.json) results. The Apple host was an M4. Its default Clang target in this experiment was `apple-m1`. The Linux default was `x86-64`. The lowering adapter deliberately fails on an unexpected shape.

Every target ran an independent arithmetic check on 116,814 tuples, including seven all-alias cases, on each of the original, disabled, isolated and expanded forms. The driver and ordinary C++ also ran with address and undefined-behavior sanitizers. The standard native assembly and machine bodies were rechecked against the archived first run. Raw machine files stay on the worker.

## Observing LLVM's choices

[trace_choices.py](trace_choices.py) operates separately on a fully built, trusted Clang 23.1.7 Ninja release tree on macOS. The original tree had a compilation database, Clang and its resource headers, and a static LLVMCodeGen archive. Only the observer's private directory is changed. Pass the original LLVM build directory, a fresh output directory, and compatible SDK and libc++ paths. This step is optional.

```sh
python3 -B trace_choices.py "$BUILD" "$NEW" --sdk "$(xcrun --show-sdk-path)" --libcxx "$LIBCXX"
```

The script uses a VFS overlay to recompile MachineScheduler.cpp with diagnostic output, replaces that archive member in a copy, relinks privately and compares objects with the uninstrumented build. It records candidate comparisons within one queue separately from comparisons between ends. These diagnostic builds never participate in timing.

In the [recorded Apple default](../data/shuffle/arm64/choices.json), there were 142 candidate visits. Subtract the 35 first candidates, which faced no incumbent. Of the remaining 107 comparisons, 95 reached the node-order fallback. A candidate can appear more than once. These are comparison counts, not instruction counts. The 20 comparisons between opposite ends are separate. Turning the latency preference back on left the pick sequence unchanged. The observer also records the distinct A55 behavior.

The control with `-disable-latency-sched-heuristic` removes a disabling feature. Its trace verifies that the policy bit changed. The compiler pass retained its other priorities. We do not infer that a single preference caused the outcome.
