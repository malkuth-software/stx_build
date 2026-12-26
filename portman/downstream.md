# D08 • Downstream compatibility

SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

Use the two successful [self-builds](judge.py) at their original paths. The driver under test changes between trials. Use one physical path, one verified resource directory, a fresh out-of-source build for each side, and the same SDK and release flags. The comparison covers build behavior and products. It supplies no performance evidence.

## Offline inputs

On a source machine set `REPOS` to a directory with the four sibling Git repositories `stxlib`, `stx`, `gui_forms` and `template_harness`. They must already contain the commits pinned in [dogfood.py](dogfood.py). Run from the STX.Build repository. Set `INPUTS` to a fresh directory outside those repositories.

```sh
python3 -B portman/dogfood.py snapshot --repos "$REPOS" --out "$INPUTS"
```

Use `--suite stxlib`, `--suite stx` or `--suite gui_forms` to export just one suite. Copy the resulting directory to the worker. These archives contain the exact committed downstream sources, excluding uncommitted edits and Git metadata. Keep input archives, build commands and logs private. The receiver checks the archive digest, commit selector, paths, lengths, modes and complete Git tree. The harness checkout convention expands LF to CRLF for two PowerShell scripts. Undo that expansion on those two files before checking the tree. Leave other bytes unchanged.

| Suite | Source selection | Required observations |
|---|---|---|
| stxlib | 2707e803 | Shared allocator state with stx_minmallocpp, 19 upstream CTest cases covering the two-module allocator, memory, ownership, text, heap, paths, maps, parsing and glyphs |
| stx | 2629cb3 with its own 3ab72e4 STXlib pin | Complete default CMake build and CTest graph. Include the PNG, JSONTestSuite and Vorbis cases, the Python deflate oracle and both raw Skia raster records. |
| gui_forms | 9c79a131, stx 535cbdc, STXlib a2b1de5 and harness 55be3f61 | Form compiler and its upstream target dependencies, including an isolated nested STX package, the cast pass and the real localizable plugin. Build the plugin with one stock source/generated header union. Require the literal probe and plugin flags. Generate the reference owned-events header and schema, verify both, require refusal of a stale header and verify regeneration. |

This explicitly exercises the shared-library lifetime boundary in STXlib and the separate, single-module runtime of GUI.Forms. Each project consumes its own locked revision. The JSON and map sources overlap parts of the optional compiler training corpus. Any performance study that uses trained binaries must identify that overlap.

## Arm64 macOS worker

Set `WORK` to an external, writable directory holding the self-build roots `AS` and `BS`. Set `LOCK` to the worker's shared measurement lock and `INPUTS` to the copied directory. Use absolute paths. Supply the existing macOS 15.4 SDK as `SDK`. The GUI.Forms toolchain additionally requires the original, locally available `ld64.lld` 23.1.7-gf1 executable as `LINKER` and the `llvm-23.1.7-macos14-arm64.tar.xz` archive from llvm-runtimes-23.1.7-rt1 as `RUNTIME`. Both are checked against the pinned harness hashes before use. No network fetch is needed.

```sh
set -eu
for suite in stxlib stx; do
  python3 -B portman/dogfood.py compare --suite "$suite" \
    --control "$WORK/AS" --candidate "$WORK/BS" --inputs "$INPUTS" \
    --sdk "$SDK" --lock "$LOCK" --out "$WORK/checked-$suite"
done
python3 -B portman/dogfood.py compare --suite gui_forms \
  --control "$WORK/AS" --candidate "$WORK/BS" --inputs "$INPUTS" \
  --sdk "$SDK" --linker "$LINKER" --runtime "$RUNTIME" \
  --lock "$LOCK" --out "$WORK/checked-gui_forms"
```

Each call owns a fresh output directory, records the active step in `status.json`, and enforces a 5 GiB free-space floor and 2 GiB observed workspace budget. The check samples disk allocation at phase boundaries and during long processes. It cannot detect a peak entirely between samples. Compiler paths, packages and temporary working directories are independent of existing installations. Only the disposable stock workspace is removed between roles, after hashing its products and recording its tests. On successful comparison, remove the disposable candidate workspace and staged inputs too. Keep differences and failed work for inspection. Repeat a failed suite at a fresh output path.

A successful `dogfood.json` holds the compiler, source, resource and inventory digests and observed counts. The per-role inventory includes native objects, archives, modules, programs, tested data products, command graph hashes and test names. Equal compiler failures, an absent plugin, a skipped required test or different outputs cannot pass. The GUI.Forms scope is the actual form compiler and its dependencies. Qualifying the complete SDK, Gallery and other applications requires separate runs.
