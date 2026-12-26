# Clang3 direct components

SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

This directory builds and checks two additional executables for macOS on Arm64. They link the actual Clang frontend and integrated assembler entry bodies separately to the matching Portman libraries. Each works in a prefix with its resource headers and no ordinary compiler executable. The direct driver remains available independently. Its normal compilation path and the measured compiler graph are unchanged.

| Executable | Invocation | Consumer |
|---|---|---|
| `clang3-cc1` | `clang3-cc1 -cc1 ...` | Complete frontend arguments, including the selector |
| `clang3-cc1as` | `clang3-cc1as -cc1as ...` | Machine assembler arguments following the selector |

Use the argument tail that would follow `clang` for a direct tool call. A response file may supply the selector. An absent or mismatched selector fails. Use the ordinary driver for automatic include and library selection, source-language defaults and complete links. These ports have the same low-level option contract as the corresponding LLVM 23.1.7 tools.

## Build and qualify

Start with the [matched compiler builds](../README.md) and two successful [self-builds](../judge.py). Leave the source and build trees in their original directories. The generated CMake exports refer to those paths. The standalone recipe accepts the output roots of the self-builds or completed, uninstrumented forge builds. Use a trusted local source tree and toolchain. The test loads and invokes a native plugin and runs the small program built from the fixed source in [component_probe.py](component_probe.py).

From the STX.Build root, set `WORK` to the work directory containing `AS/tree` and `BS/tree`, `LLVM_BIN` to the directory containing the matching `llvm-nm` and `llvm-objdump`, and `LOCK` to the build worker's shared lock path. Use absolute paths. The output must be a fresh directory outside the repositories and build inputs. The worker must have its macOS SDK and command-line tools selected.

```sh
python3 -B portman/components/build.py \
  --control "$WORK/AS" --candidate "$WORK/BS" \
  --llvm-bin "$LLVM_BIN" --out "$WORK/components" --lock "$LOCK"
```

The recipe verifies the source selection, compiler identities, generated package directories, archive locations and build settings. For a self-built compiler, it also checks each selected archive against the final trial's recorded product manifest. It configures a separate CMake build, checks the actual link commands, builds both tools, and checks their linked libraries and entry symbols. No installation into the original compiler tree is required.

The frontend uses the same dynamic export policy as the Apple Clang build. The test compiles LLVM's [PrintFunctionNames](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.7/clang/examples/PrintFunctionNames/PrintFunctionNames.cpp) with the stock headers as a separate bundle. Every undefined external that the stock export trie supplies to this plugin must also be exported by the candidate driver and frontend. The plugin must load successfully, print a known declaration, and produce its expected diagnostic on an invalid plugin argument. Additional plugins require their own checks.

The direct tools, stock Clang and Portman's native driver run in separate rounds at identical paths. The tests recreate the same input spelling and check statuses, standard streams and object bytes, including failure paths. They also pass bitcode to each matching `llc`, assemble the result, link a native object with the system linker and run the resulting program. The independent round has neither `clang` nor `clang++` in its prefix, and the executable search path is empty. The tools operate on explicit requests. These tests do not establish interchangeability of arbitrary split optimization pipelines.

A successful run leaves `bin/clang3-cc1`, `bin/clang3-cc1as`, `lib/clang/23` and the compact `components.json` in the output directory. Keep the diagnostics, package paths, link commands and test files private. The JSON report binds both tested images to the exact compiler and can accompany those binaries for packaging.

## Example

```sh
printf 'int answer(void) { return 42; }\n' > answer.c
"$WORK/components/bin/clang3-cc1" -cc1 -triple arm64-apple-macosx14.0.0 \
  -O2 -S -o answer.s answer.c
"$WORK/components/bin/clang3-cc1as" -cc1as -triple arm64-apple-macosx14.0.0 \
  -filetype obj -o answer.o answer.s
```

Run the synthetic controls without invoking a compiler using `python3 -B -m unittest discover -s portman/components/tests`. They exercise validation of commands, manifests, export sets and isolated staging. The native build and differential checks are separate.

Portman additions use the [repository license](../../LICENSE). The original Clang entry bodies, LLVM libraries and resource headers remain under the terms and notices of the LLVM release. Keep its notices when distributing the binaries.
