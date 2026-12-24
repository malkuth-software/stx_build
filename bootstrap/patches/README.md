# The patched base

The owner ruled on 2026-12-23 that Clang's source may be patched, because we build our own derivative chain. These seven diffs are the source fixes that `repeats/RESULTS.md` measured as a set ("survivors4"). Each one reads a value once where Clang read it again after a store or call that could not change it.

| Order | Diff | Fix |
|---|---|---|
| 01 | `01-pushback.diff` | `SmallVector::push_back` (trivially copyable) reads the size once |
| 02 | `02-builtinid.diff` | `FunctionDecl::getBuiltinID` fetches the attribute list once |
| 03 | `03-append.diff` | `SmallVector::append` reads the size once |
| 04 | `04-emplace.diff` | `emplace_back` and the non-trivial `push_back` read the size once |
| 05 | `05-swap.diff` | `SmallVector::swap` reads sizes and buffers once |
| 06 | `06-annotation.diff` | `tok::isAnnotation` is defined inline |
| 07 | `07-profile.diff` | the `Profile` functions read their kind fields once |

`entries`, `kindrank` and `tokenlexer` are not here. entries made Clang do more work. kindrank and tokenlexer did not beat the noise.

[`tools/base.py`](../tools/base.py) builds the base:

```sh
python3 -B tools/base.py "$SRC" "$STOCK" "$BASE" --lock "$LOCK"
python3 -B tools/compiler.py "$BASE/tree" "$PWD/../scheduler" "$CORE" "$ENGINE" "$OUT"
```

The script clones `SRC` and applies every diff in this directory in name order. Each diff must apply with its exact context. A line offset left by an earlier diff to the same file is recorded. Any other mismatch stops the build. The tree is configured with the seed's compilers and the options in `rounds.py`. The build stops if the resulting CMake cache differs from the seed's in anything except its own paths. It then builds every program the seed built, plus the resource headers. `$BASE/tree` can be passed to `compiler.py` and `rounds.py` wherever they take the stock build. The private compiler's four overlays (MachineScheduler, MachineSink, TargetPassConfig, BackendUtil) touch none of the patched files. They apply unchanged and are compiled against the patched headers.

On the M4 the base compiled the twelve judge files to stock's objects. The private compiler on the base gave stock's objects without switches, and with the d switches it gave the same objects as on stock. Three rounds of Clang building Clang, with d-on-base in the middle round, ended byte-identical to the first round. Against stock, the Clang built by d-on-base retired 0.67% fewer instructions and spent 0.87% fewer cycles on the twelve files ([results](../results/patches-2026-12-23.md)).
