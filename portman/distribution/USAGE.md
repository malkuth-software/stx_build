# Clang3 for Apple Silicon

The extracted prefix contains an Arm64 macOS compiler built from Clang 23.1.7, its matching resource headers, LLVM code generator and LLD. Keep the prefix together. The terms and notices under `share/portman` travel with it.

Use an Apple Silicon Mac with the macOS SDK and command line developer tools. Run the following from the extracted directory.

```sh
./bin/clang3 --version
./bin/clang3 -print-resource-dir
./bin/clang3++ -std=c++20 -isysroot "$(xcrun --sdk macosx --show-sdk-path)" -fuse-ld=lld -o example example.cpp
```

The names `clang3` and `clang3++` select the C and C++ drivers. The conventional Clang and LLD names are available in the same directory. A project can select these drivers by absolute path without changing the system compiler. The package contains no SDK, C++ standard library, compiler-rt archives, sanitizer runtimes or host build utilities. Programs needing those facilities must supply them separately.

The compiler runs directly. If the distribution includes `bin/clang3-service`, one trusted caller can run several noninteractive jobs through the optional private controller. The bundled client requires Python 3.11 or later. The following command submits a version query.

```sh
PYTHONPATH="$PWD/python" python3 -B -m portman.client --service "$PWD/bin/clang3-service" --bin "$PWD/bin" clang3 --version
```

Pass `--jobs JOBS.jsonl` in place of the final tool and its arguments to run successive jobs. Each input line is one JSON array of strings with the tool name first. The controller persists and each job runs in an isolated child. Trust requirements are the same as for an ordinary compiler, including plugins and tools selected by its options.

The file `manifest.json` records binary identities, provenance and exact file contents. For an archive from another machine obtain an independent digest and the trusted verifier from the STX.Build checkout first. Use `python3 -B portman/package.py verify --archive ARCHIVE --sha256 DIGEST`. The copy of the verifier under `share/portman` also supports this command once its origin has been verified.
