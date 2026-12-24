# MIR

MIR is the total compiler system of STX.Build. It replaces the whole Clang pipeline for C and C++ on x86-64 and AArch64, on Linux, macOS and Windows. The complete plan is `planning/MIR.md` on the [`stx_build` branch of malkuth-software/notes](https://github.com/malkuth-software/notes/tree/stx_build); the brief of each program is in `planning/briefs/` there.

Each program lives in its own folder here and is built alone with its parents:

```text
mir/<program>/mir.manifest          modules, their sources, parents, tests and generator steps
mir/<program>/include/mir/<program>/ the program's interface; only its integrator changes it
mir/<program>/src/                  one or more files per module
mir/<program>/tests/                tests for classes of fault
mir/<program>/tools/                the program's own tool, mir-<program>
```

A program includes headers only of the parents the plan lists for it. MIR is written in the MIR dialect (plan, section 3, rule 1): C++20 under the house style, with no exceptions, no run-time type information, and no standard library, operating-system or compiler intrinsic header. It is built by `mir/boot/seedbuild.cpp` from a pinned seed until it builds itself.
