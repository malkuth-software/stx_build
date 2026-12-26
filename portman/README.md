# Portman Project · Clang3

Portman replaces pieces of the C and C++ compiler while preserving the ordinary Clang 23.1.7 interface. The recipe builds a real compiler from LLVM sources with independently removable changes. The bootstrap compiler is needed to construct the first executable. It does not run in place of that executable on a new translation unit.

The initial target is a macOS Arm64 host producing AArch64 and x86 code. The source retains the upstream driver, language implementations, ABI machinery, optimizer, code generators and linker except for the explicit substitutions below. A successful build on one host only establishes behavior tested there. See the [system designs and acceptance criteria](https://github.com/malkuth-software/notes/tree/stx_build/planning/portman) and [qualification records](https://github.com/malkuth-software/notes/tree/stx_build/results/portman).

## Qualification status

Treat earlier compiler builds B0 and BS as superseded. Their SmallVector changes did not fully preserve the behavior of overloaded address operators. The corrected [base overlays](overlays/base/README.md) retain the reference implementation for affected types. Compare [the address-selection test](tests/vector_address.cpp) against the original, earlier and corrected headers before qualifying the new build. Compiler acceptance requires a fresh self-build, downstream checks and the full matched comparison with this source.

The [resident controller](service/README.md), [private client](client/README.md), [independent tools](components/README.md), [downstream checks](downstream.md), [packaging](distribution/README.md), [trace check](trace_check.py) and [compiler accounting](counters.py) are under qualification. The M4 runs for these additions are pending. A source revision on this branch is a development snapshot. Consult the linked qualification records for the exact tested revision before relying on a result.

## What changes

| Area | Implementation and ownership |
|---|---|
| [Base](overlays/base/README.md) | Reuse known extents in eligible SmallVector operations. Read existing attributes and profile discriminants once. Preserve the external token predicate. |
| Physical source lines | The STXlib fork finds line ends in bounded batches. Clang retains the line table, its allocator and its representation. |
| Lexing | Recognize consecutive ASCII identifier bytes in whole readable groups. Return to the normal lexer at the first exception. |
| Source coordinates and diagnostics | Reuse a valid local interval, distribute sparse inclusion IDs and avoid repeated searches of known diagnostic state. |
| AST | Retrieve a declaration's attribute range through one owner lookup. |
| LLVM | Specialize the default address-space queries, preserve the precise words of structural keys and skip an analysis deletion pass when every result survives. |

These changes concern **work performed by the compiler**. No new optimization level, CPU specialization, profile or cache is injected into a user's translation unit. Run the control and the candidate against the same unmodified input before crediting a change.

## Reproduce a build

Use Python 3.11 or newer, Git, tar, CMake, Ninja, a matching macOS SDK and a Clang 23.1.7 bootstrap installation. Keep LLVM separate. Obtain the [23.1.7 release archive](https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.7/llvm-project-23.1.7.src.tar.xz) and a local clone of [STXlib](https://github.com/malkuth-software/stxlib/tree/2707e8038d01bd3ae8883514b607f138d9996a8b) containing the pinned revision.

| Input | Pin |
|---|---|
| LLVM source SHA-256 | `dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c` |
| STXlib commit | `2707e8038d01bd3ae8883514b607f138d9996a8b` |
| Shared source checkers | [template_harness at b2c2c01](https://github.com/malkuth-software/template_harness/tree/b2c2c01a8a2e8773b6090a202583c20888c29ab4/harness) |

Run from the STX.Build root. Set `LLVM_ARCHIVE`, `STXLIB`, `SEED_BIN` and `WORK` to absolute paths. Use a separate existing work directory outside the repositories with room for multiple LLVM builds. Set `LOCK` to the shared measurement lock path on the build worker. Its parent directory must exist. All participants on the worker must honor the same lock. Set `PORTMAN_HARNESS` to the pinned checkout's `harness` directory for source checks. Use a fresh output directory name for each command.

```sh
python3 tools/preflight.py --all
python3 -B portman/forge.py prepare --archive "$LLVM_ARCHIVE" --kind stock --out "$WORK/stock"
python3 -B portman/forge.py prepare --archive "$LLVM_ARCHIVE" --kind portman --stxlib "$STXLIB" --out "$WORK/candidate"
python3 -B portman/forge.py build --source "$WORK/stock" --out "$WORK/A" --seed-bin "$SEED_BIN" --lock "$LOCK"
python3 -B portman/forge.py build --source "$WORK/candidate" --out "$WORK/B" --seed-bin "$SEED_BIN" --lock "$LOCK"
"$WORK/B/tree/bin/clang++" --version
```

To use an offline STXlib input, pass an uncompressed archive produced by `git archive --format=tar 2707e8038d01bd3ae8883514b607f138d9996a8b` in its checkout. The recipe checks file names, executable bits and contents. The fork adds only the files in [stxlib/](stxlib/) unless an explicit service layer is requested. Host overrides stay private to their consumers.

The recipe writes source and build manifests last. Reject a directory without its completion manifest. An interrupted run may be inspected in place. Keep raw manifests and logs private because they contain local paths and command lines. The source builder supports repeated `--omit` with patch stems for ablation. An optional `--order` selects the saved Apple linker order for the compiler itself.

## Training controls

Use a second, instrumented build for training. Use the same paths relative to the source root, flags and training jobs for the two compilers. Supply a matching `llvm-profdata`. The recipe trains on STXlib sources independent of the timed Clang build. Do not exchange profiles between different compiler sources.

```sh
python3 -B portman/forge.py build --source "$WORK/candidate" --out "$WORK/BI" --seed-bin "$SEED_BIN" --lock "$LOCK" --instrument
python3 -B portman/forge.py train --build "$WORK/BI" --stxlib "$STXLIB" --out "$WORK/BT" --profdata "$SEED_BIN/llvm-profdata" --lock "$LOCK"
python3 -B portman/forge.py build --source "$WORK/candidate" --out "$WORK/BP" --seed-bin "$SEED_BIN" --lock "$LOCK" --profile "$WORK/BT"
```

For the matched control repeat with stock, AI, AT and AP. Construction and training costs are distinct from the time to build an unmodified project. A profile trained with one configuration is an input to that configuration's self-build.

## Licensing

Portman code and changes use [Apache-2.0 WITH LLVM-exception](../LICENSE). Keep the license and notices accompanying the original LLVM release and STXlib with redistributions. The included layout data comes from the earlier STX.Build study identified in the [base provenance](overlays/base/README.md).
