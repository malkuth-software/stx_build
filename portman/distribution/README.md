# Packaging a Portman toolchain

Use the source checkout on a trusted build worker. The recipe accepts a completed Portman Release build or a verified fixed point from the self-hosting judge. Keep source, evidence, components and their tool directories stable throughout. Do this outside competing builds and measurements. The smoke run uses the shared measurement lock.

## Pack

Set `SOURCE` to the exact prepared LLVM source directory containing `llvm`, `clang`, `lld` and `compiler-rt`. Its parent contains `source.json` and the compiler's STXlib fork. Set `TREE` to the directory containing `bin` and `lib`, immediately under the matching judge or forge output. Set `ARCHIVE` to a fresh absolute filename outside these directories and the checkout. Its parent directory must already exist. Keep the archive and logs private.

```sh
python3 -B portman/package.py pack --tree "$TREE" --source "$SOURCE" --out "$ARCHIVE"
```

To include the optional service and client, add both `--service "$SERVICE"` and `--service-report "$SERVICE_RESULT/service.json"`. Run the [service verification](../service/README.md) against the exact driver being packaged. Both executable hashes and the client library must match that successful run. The service uses its own STXlib child-process extension. Leave the compiler's prepared source unchanged.

To include independent compiler components add `--components "$COMPONENT_BIN"` and `--component-report "$COMPONENT_RESULT/components.json"`. The report must contain `passed` set to true, `compiler` equal to the compiler's SHA-256, and `products` mapping each selected name to its verified SHA-256. Only `clang3-cc1`, `clang3-cc1as`, `opt`, `llvm-ar`, `llvm-as` and `llvm-dis` are accepted. A distinct executable must exist for every reported name.

The packer checks the prepared source, compiler, llc, lld, optional products, ordinary aliases and complete resource inventory. It reads the resource digest from the self-build result. Only the seeded M4 Release path uses the fixed 303-file reference inventory because its construction report has no resource digest. Each image must be a thin Arm64 Mach-O executable with system-only dynamic library loads. The packer copies bytes without editing signatures. Its `local_labels` result lists the names of executables containing possible host path prefixes. A label requires review before redistribution. This scan cannot guarantee a binary contains no private information.

The gzip header contains no filename or timestamp. The tar uses fixed names, permissions, order, ownership and timestamps. Repacking unchanged inputs with the same Python and compression implementation gives the same bytes. The packer reopens the completed archive, checks every member and publishes it with an exclusive hard link on the destination volume. A failure leaves an existing output untouched. The final JSON on standard output contains `archive_sha256`, the manifest digest and a compact product summary. Keep that digest separately.

## Verify and test relocation

Set `DIGEST` to the trusted archive SHA-256. The verification operation needs only Python 3.11 or newer. It never runs code from the archive. Structural checks alone cannot authenticate the source of an archive.

```sh
python3 -B portman/package.py verify --archive "$ARCHIVE" --sha256 "$DIGEST"
python3 -B portman/package.py smoke --archive "$ARCHIVE" --sha256 "$DIGEST" --out "$FRESH" --lock "$LOCK"
```

The smoke command executes the verified binaries on the Arm64 macOS build worker. It creates a new private extraction directory whose path contains a space. Only exact canonical entries are admitted. Links to fixed sibling names are created after regular files. Tests exercise the aliases, resource lookup, C preprocessor, Windows-target COFF, ELF from llc, LLD entry points and a C++20 program using the installed SDK's vector header. The application links through the packaged Mach-O linker and runs locally. Dedicated frontend, assembler and service probes run when present. The command writes `smoke.json` after every probe passes. Keep its other files private for diagnosis.

See [the packaged guide](USAGE.md) for the installation layout and required external tools. Preserve all notices when transferring the archive.
