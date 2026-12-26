# STX.Build

STX.Build is the compiler chain of malkuth-software: LLVM and Clang, with the changes of our own that order work by its cost. Its parts are Priroda, which orders the innermost window stall by stall, and the inspector, which clears false fences and passes solved functions up as bounds. Clang is the first program it builds.

The design, with the owner's words first, is `planning/DESIGN.md` on the [`stx_build` branch of malkuth-software/notes](https://github.com/malkuth-software/notes/tree/stx_build). How to work here is in [AGENTS.md](AGENTS.md).

| Folder | What |
|---|---|
| [`portman/`](portman/README.md) | The Portman Project, Clang3, its compiler replacements, build recipe and checks |
| [`priroda/`](priroda/README.md) | Priroda, the cost engine and orderer (formerly stx_priroda) |
| [`scheduler/`](scheduler/README.md) | the passes inside LLVM: scheduling, the allocator, early loads |
| [`bootstrap/`](bootstrap/README.md) | the private compiler build, the patched base, the function order and the judges |
| `machine/` | the machine model of the window |
| `src/`, `tools/`, `bench/`, `examples/` | the inspector (formerly stx_analysis): [what it does](docs/inspector.md), [its design](docs/inspector-design.md) |
| `docs/` | measurements and how each was made |
| `evidence/` | records the docs cite |
| `tests/` | the tests |

Work in progress is on branches: `compiler`, `fences`, `layout`, `patches`, `registers`, `requests` and `sim`. The histories of the two earlier repositories are kept: stx_analysis is this repository's own history, and stx_priroda's comes in under `priroda/`, with its branches as `priroda/*`.

Licensed under Apache-2.0 WITH LLVM-exception, the licence Clang uses ([LICENSE](LICENSE)). The exception keeps attribution requirements from reaching programs merely because compiling them embeds runtime code.
