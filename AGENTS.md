# Working on stx_priroda

Before changing first-party code, every contributor and delegated worker reads the complete [GUI.Forms house style](https://github.com/malkuth-software/notes/blob/main/HOUSE_STYLE.md), including the storage addendum, and [implementation guardrails](https://github.com/malkuth-software/gui_forms/blob/main/AGENTS.md). Use an authorized local copy if necessary. Read DESIGN.md before changing the model. C++20, explicit types, named functions, bounded workspaces, typed ownership and no implicit control or allocation in kernels. Keep upstream LLVM source separate. Do not weaken the checks to accommodate new code.

No Clang invocations, profiling, sweeps or intensive processing on the Neo workstation. Use a designated build worker with an isolated tree, resource limits and verified free space. Do not touch another running build. Run the style checks and the whole test suite with sanitizers on the worker. Do not commit machine paths, private source, raw addresses or user traces.

A model result is not a measurement. Separate static work, dynamic operations, time and executable size. Preserve baselines, failures, tool versions, inputs and the command to reproduce each claim. Reject unsupported transformations.
