# MIR manifests

Status: frozen, version 1 (confirmed by MIR.Core's integrator, 2026-12-24)

Every program of MIR declares itself in one file, `mir/<program>/mir.manifest`, which `seedbuild` (stage 0 of the bootstrap) and later MIR.Build read as the complete description of what the program contains and what it may see: its modules in inheritance order, each module's public headers, sources, parents and link texts, its test programs, its tools, and the steps that generate sources by running a tool. The format admits no pattern, variable, computation or conditional other than a source's or link record's operating system and architecture, so that from the manifests alone the builder derives every compile command, every include view, every archive and every link, and so that the lower triangle of the plan (rule 9 of `planning/MIR.md`, section 3) holds by construction: a source sees exactly the headers of its module and of that module's declared parents, transitively, and nothing else of MIR's tree.

## 1. Grammar

The grammar is ABNF over bytes (RFC 5234), with the case-sensitive string notation `%s"..."` of RFC 7405; `SP` is `%x20`, `LF` is `%x0A`, `DIGIT` is `%x30-39`. The constraints of section 2 that a context-free grammar cannot carry (segment values, prefixes, extensions, references, limits) are stated there and are part of the format.

```abnf
manifest       = *ignored program-rec LF *ignored *block
block          = module-block / test-block / tool-block
module-block   = module-rec LF *( ignored / module-item LF )
test-block     = test-rec   LF *( ignored / test-item   LF )
tool-block     = tool-rec   LF *( ignored / tool-item   LF )
module-item    = header-rec / source-rec / parent-rec / link-rec / link-word-rec / generate-rec
test-item      = source-rec / uses-rec / data-rec
tool-item      = source-rec / uses-rec

ignored        = [ comment ] LF
comment        = "#" *cbyte

program-rec    = %s"program" SP name
module-rec     = %s"module" SP name
test-rec       = %s"test" SP name
tool-rec       = %s"tool" SP name
header-rec     = %s"header" SP path
source-rec     = %s"source" SP path [ os-cond ] [ arch-cond ]
link-rec       = %s"link" SP path [ os-cond ] [ arch-cond ]
link-word-rec  = %s"link-word" SP word [ os-cond ] [ arch-cond ]
parent-rec     = %s"parent" SP reference
uses-rec       = %s"uses" SP reference
data-rec       = %s"data" SP path
generate-rec   = %s"generate" SP reference *( SP path ) SP "->" 1*( SP file-name )

os-cond        = SP %s"when" SP %s"os" SP os
arch-cond      = SP %s"when" SP %s"arch" SP arch
os             = %s"linux" / %s"macos" / %s"windows"
arch           = %s"x86_64" / %s"aarch64"

reference      = name [ "." name ]
name           = lower *( lower / DIGIT / "_" )
lower          = %x61-7A

path           = file-name *( "/" segment )
segment        = 1*pbyte
file-name      = lead *pbyte
lead           = %x21-22 / %x24-2C / %x2E / %x30-5B / %x5D-7E / utf8-multi
pbyte          = lead / "-"
word           = 1*wbyte
wbyte          = %x21-22 / %x24-7E / utf8-multi
cbyte          = %x09 / %x20-7E / utf8-multi

utf8-multi     = utf8-2 / utf8-3 / utf8-4
utf8-2         = %xC2-DF utf8-tail
utf8-3         = %xE0 %xA0-BF utf8-tail / %xE1-EC 2utf8-tail
               / %xED %x80-9F utf8-tail / %xEE-EF 2utf8-tail
utf8-4         = %xF0 %x90-BF 2utf8-tail / %xF1-F3 3utf8-tail
               / %xF4 %x80-8F 2utf8-tail
utf8-tail      = %x80-BF
```

The grammar fixes the lexical rules completely. A manifest is UTF-8 without a byte-order mark, every line, the last included, ends in `LF`, and no `CR`, tab (outside a comment), `DEL` or other control byte appears. A record is a keyword and its arguments separated by exactly one space, with no leading or trailing space. A line that is empty or whose first byte is `#` is ignored; there is no comment after a record, no continuation, no quoting and no escape. A path therefore contains no space, no `#`, no `\`, no byte below `0x21` and no `DEL`, and does not begin with `/` or `-`. The record keywords are exactly those above, in lower case.

## 2. Records

### 2.1 Names, references and paths

A name matches `[a-z][a-z0-9_]*` and is at most 64 bytes. The name of the `program` record equals the name of the folder that holds the manifest and is one of the programs of the plan's table (section 3.1). Within one manifest, every block's name is distinct across all three kinds, so that `<program>.<name>` addresses exactly one module, test or tool of MIR.

A reference in `parent`, `uses` or `generate` is either a bare name, which names a block of the same manifest, or `<program>.<name>`, which names a block of another program. A reference qualified by the manifest's own program is an error: each block has one spelling.

A path is relative to the folder of the manifest and lies inside it: no segment is empty, `.` or `..`, and the path does not begin with `/`. A path is at most 1,024 bytes and a segment at most 255. On the file system the path names a regular file reached through real directories: the builder examines every component without following symbolic links, so that neither a link to a file nor a linked directory admits anything outside the folder. No two declared paths of one program are equal under ASCII case folding, because the trees are edited on case-insensitive file systems and mirrored to the build host.

### 2.2 `program <name>`

The first record of the manifest, and the only one of its kind. Comments and blank lines may precede it.

### 2.3 Blocks

Every record after `program` belongs to a block. A block is opened by `module <name>`, `test <name>` or `tool <name>` and holds the records that follow it until the next opener or the end of the manifest. A record outside the kinds its block admits is an error. Blocks of the three kinds may appear in any order, subject to the rule that everything a block references is declared before it (section 2.9); the customary order is modules, then tests, then tools, except that a tool run by a `generate` step precedes the module that runs it.

### 2.4 Module records

`header <path>` declares a public header of the module. The path begins with `include/mir/<program>/` and ends in `.hpp` or `.h`. Its include name, the spelling a source writes in `#include`, is the path with the leading `include/` removed: `include/mir/core/base.hpp` is included as `mir/core/base.hpp`. A header has no condition; the include view of every target holds it. A header declared by no module is unreachable from every source of MIR.

`source <path> [when os <os>] [when arch <arch>]` declares a file of the module. A path ending in `.cpp`, `.c` or `.S` is compiled; a path ending in `.hpp` or `.h` is a private header, compiled by nobody and reachable only by a relative `#include "..."` from a source of the same module in the same directory or beneath it (section 3.2). A source path does not begin with `include/`. Sources are compiled and archived in the order of their records.

`parent <reference>` declares that the module's sources and headers may include the headers of the named module. The named block is a module, declared earlier in this manifest or in the manifest of a program that the plan's table admits as a parent of this program. Parents are transitive: a module sees its parents' parents. A parent is named at most once in a block and a module is never its own parent. Declaring a parent already reached transitively is admitted and changes nothing.

`link <path> [when os <os>] [when arch <arch>]` declares a file that the linker consumes for every image whose closure (section 3.2) contains the module. Exactly two kinds are admitted. A `.tbd` text stub carries `when os macos` and is passed to the Mach-O linker as written. A `.def` module-definition file carries `when os windows` and is turned by the seed's `llvm-dlltool`, for the target's machine (`i386:x86-64` or `arm64`), into an import library, which is passed to the COFF linker. A link path does not begin with `include/`.

`link-word <word> [when os <os>] [when arch <arch>]` declares one word of the linker driver's command line, taken verbatim. The word contains no space, no `#` and no byte below `0x21`; the path rules do not apply to it, so it may begin with `-` or contain `/`, `:` or `=`. It enters the link command of every test and tool image whose closure contains the module, after the seed's link words (section 3.5). `link` and `link-word` are the only records that affect a link command; no record affects a compile command.

`generate <tool> <inputs...> -> <outputs...>` runs a tool to produce files of the module. `<tool>` references a tool declared earlier in this manifest or a tool of an admitted parent program. The inputs, zero or more, are paths of the program's folder (never generated files); they are references, not declarations, and may name any file of the folder, declared or not, each at most once in the record. The outputs, one or more, are bare file names, unique among all generate outputs of the program, each ending in `.cpp`, `.c` or `.S` (a generated source, compiled with the module's sources at the position of the `generate` record, in output order) or `.hpp` or `.h` (a generated header, whose include name is `mir/<program>/<output>` and which belongs to the include view exactly as a declared header of the module does). A generated header's include name differs from every declared header's include name of the program. Outputs are a function of the tool and its inputs, never of the target: a generator that must distinguish targets emits every variant behind the preprocessor.

A module holds at least one `header`, `source` or `generate` record.

### 2.5 Test records

A test block declares one test program. `source` is as in a module; `uses <reference>` names a module whose headers the test's sources see and whose objects the test links, under the same rules as `parent`; `data <path>` declares a file that the test reads at run time, delivered to it under its manifest-relative path in the folder that `MIR_TEST_DATA` names (section 3.6). A data path does not begin with `include/`. A test holds at least one `source` and at least one `uses`.

The expected shape is one test program per program: its `tests/all.cpp` lists every module's test table explicitly, the per-module test sources `tests/<module>_test.cpp` stand in the same block, and the block `uses` every module tested.

### 2.6 Tool records

A tool block declares one executable built from its `source` records, seeing and linking the modules it `uses`; it holds at least one `source`. The image of the tool named after its program is `mir-<program>`; any other tool's image is `mir-<program>-<tool>`. A tool referenced by a `generate` record holds at least one source admitted for `x86_64-linux`, the machine the builder runs on.

### 2.7 Conditions

A target is an architecture and an operating system, named `<arch>-<os>`: `x86_64-linux`, `aarch64-linux`, `x86_64-macos`, `aarch64-macos`, `x86_64-windows`, `aarch64-windows`. A `source`, `link` or `link-word` record without a condition applies to every target; `when os <os>` restricts it to targets of that system; `when arch <arch>` to targets of that architecture; both together, in that order, to the one target that satisfies both. There is no disjunction and no negation: a file needed on two of the three systems either selects its contents by the preprocessor and carries only the condition it shares, or is split into one file per system. Modules, tests and tools belong to a target only through these conditions: a module none of whose compiled sources applies to a target contributes headers, link texts and link words but no objects; a test or tool none of whose sources applies to a target is absent from it. Validation (section 3.1) is the same for every target, so that a manifest valid for one target is valid for all.

### 2.8 Limits

A manifest is at most 1 MiB; a line at most 4,096 bytes before its `LF`; a manifest holds at most 4,096 blocks and a block at most 4,096 records; a `generate` record has at most 256 inputs and 256 outputs; at most 30 programs are reached by one request. A manifest that exceeds a limit is refused with `limit` before anything else of it is used.

### 2.9 Order

Order is meaning. A block is declared before every block that references it, so declaration order within a manifest is a topological order of its modules. The builder compiles and archives a module's sources in record order, archives modules in declaration order, and derives every list of a command from these orders and from no other.

## 3. The builder

The builder runs on x86-64 Linux over a source root `R`, the directory that holds `mir/`, and an output root `OUT`. In the yard, `R` is `~/mir/<program>/src/` and `OUT` is `~/mir/<program>/out/` (`mir/boot/YARD.md`). `--root` names `R` (default: the working directory), `--out` names `OUT` (default: `$HOME/mir/<first program named>/out`), and `MIR_SEED` names the seed (default: `$HOME/mir/seed`), whose `bin/clang++` must exist; the lock is read from `R/mir/boot/seed.lock`. All manifests a request reaches are read from the same `R`; the integrator's tree carries its parents merged.

### 3.1 Reading and validation

The builder holds the plan's table of programs (`planning/MIR.md`, section 4): for each program its number, its folder name (`core`, `boot`, `order`, `base`, `cache`, `object`, `insn`, `link`, `front`, `tree`, `parse`, `abi`, `sema`, `express`, `eval`, `template`, `ir`, `lower`, `opt`, `mach`, `priroda`, `emit`, `runtime`, `driver`, `build`, `facts`, `lint`, `forensics`, `port`, `docs`) and the programs it admits as parents, every one of lower number. For a request it reads the requested program's manifest, and then the manifest of every program named by a qualified reference, transitively, each read once.

Before any compile, generation or link, the builder validates every manifest reached, completely. It checks the grammar of section 1 and the limits of section 2.8; that the program name equals the folder name and appears in the table; that every block name is unique in its manifest; that every declared path satisfies section 2.1, exists, is a regular file reached through real directories, lies inside the program's folder, carries an admitted extension and prefix for its record, and is declared once; that no two declared paths, and no two include names of the program, are equal under ASCII case folding; that every `link` carries the system its kind requires; that every `parent` and `uses` names a module declared earlier, in this manifest or in the manifest of an admitted parent program that itself validates; that every program reached is one the table admits as a parent of the program that reaches it; that no module reaches itself through its parents, which declaration order and the table's numbering exclude and which the builder confirms because the table is data; and that every `generate` tool is declared earlier, is buildable for `x86_64-linux`, and has no module in its closure that is the generating module or declared after it. It reports every error found, ordered by program number and then line, and builds nothing if there is any.

### 3.2 Views: the lower triangle by construction

The closure of a module is the module and its transitive parents across programs. The closure of a test or tool is the union of the closures of the modules it uses. The global module sequence orders programs by plan number and the modules of a program by declaration order; it is a topological order of every closure.

For each block (module, test or tool) and each output tree, the builder makes a block view `M = OUT/<tree>/view/<program>.<block>/`, a tree of real directories and symbolic links to regular files, holding exactly: under `M/include/`, at its include name, every declared header and every generated header of every module in the block's closure; under `M/<program>/`, at its manifest-relative path, every `source` of the block that applies to the target, compiled files and private headers alike; under `M/gen/`, every generated source of the block. The builder compiles each source with `M` as working directory, naming the source as `<program>/<path>` (or `gen/<name>`) and the include view as `-I include`, and with no other include directory of MIR's tree; `-nostdinc` removes every system and compiler directory. A source therefore cannot include a header outside its declared inheritance, because no such header exists in its view; an `#include "..."` relative to a source resolves in the source's directory of the view, which holds only files of the same block declared as its sources; and a relative include from a header resolves inside the include view. An include outside the view fails to compile.

A relative include can still climb out of `M` by `..` segments to an absolute location. The builder closes this by the compiler's own dependency output: every file a compile reads, as the compiler names it in its `-MD` file, lexically normalized relative to `M` (lexical and physical resolution agree because every directory of `M` is real), is an entry of the view; any other file fails the source with `outside-view`. The check reads only what the compiler reports and never scans a source.

### 3.3 Compile commands

`mir/boot/seed.lock` carries, per target `t`, the records `compile t <words...>` (target, sysroot, resource directory, `-Wdate-time -Werror=date-time`, and on COFF `-mno-incremental-linker-compatible`), `link t <words...>`, and for targets with sanitizer runtimes `link-sanitize t <words...>`, and ends with `identity <sha256>`. The command for one source of one block, for target `t` in output tree `<tree>` (`t`, or `t-sanitize` under `--sanitize`), runs with working directory `M` and is, by extension:

- `.cpp`: the wrapper `bin/clang++`; the `compile t` words; `-std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc -nostdinc++ -ffp-contract=off -fno-fast-math -fvisibility=hidden -Wall -Wextra -Werror`, with no processor selection; the optimization words, `-O2` in an ordinary tree and `-O1 -g` in a sanitized one; `-ffile-compilation-dir=/mir`; in a sanitized tree `-fsanitize=address,undefined -fno-sanitize-recover=all -DMIR_SANITIZE=1`; then `-I include -MD -MF obj/<name>.d -c <name> -o obj/<name>.o`, where `<name>` is the source's name in `M`.
- `.c`: the wrapper `bin/clang`, then as `.cpp` with the language words `-std=c11 -nostdinc -ffp-contract=off -fno-fast-math -fvisibility=hidden -Wall -Wextra -Werror`.
- `.S`: the wrapper `bin/clang`; the `compile t` words; `-nostdinc -Wall -Wextra -Werror`; in a sanitized tree `-DMIR_SANITIZE=1` alone; then `-I include -MD -MF obj/<name>.d -c <name> -o obj/<name>.o`. No optimization level, `-g`, `-ffile-compilation-dir` or C++ dialect word enters: under `-Werror` any of them may count as an unused argument while assembling. The seed driver preprocesses the file with the same include view and assembles it for the target.

Every path in the command other than the seed's own is relative to `M`, and the compilation directory recorded in a C or C++ object is the fixed name `/mir`, so the command and the object are independent of `R`, `OUT`, the time and the host. The object's key is a 128-bit digest (the first 16 bytes of BLAKE3) of the seed's `identity` record, the wrapper's name, the command's words after it, and the names and content digests of every entry of `M/include/`, `M/<program>/` and `M/gen/`; the object is stored as `OUT/store/<key>.o` and reused while its key recurs, unless `--clean` is given.

### 3.4 Generators

A `generate` step's tool is built in the `x86_64-linux` tree (never sanitized) from its own manifest records. The builder runs it in a fresh, empty directory holding each input as a symbolic link at its manifest-relative path, with an environment holding only `PATH=/usr/bin:/bin` and the argument vector `<inputs...> -- <outputs...>` (inputs as manifest-relative paths, outputs as bare names; no path begins with `-`, so `--` is unambiguous). The step succeeds when the tool exits with status 0 and the directory then holds every output as a regular file and no other new file; the outputs are stored by a digest of the tool image, the argument vector and the inputs' bytes, and placed in `OUT/<tree>/gen/<program>.<module>/`, linked from the block views that need them.

### 3.5 Archives, images and links

Each module with objects for the target has the archive `OUT/<tree>/lib/<program>/<module>.a`, whose members are its objects in compile order, named `<module>.<k>.o` for the `k`-th compiled file, written by the seed's `llvm-ar` with a symbol table, zeroed member metadata (`D`) and the target's archive format (GNU for ELF and COFF, Darwin for Mach-O). The program library `OUT/<tree>/lib/libmir_<program>.a` holds every module's members in declaration order.

A test or tool image is linked by the seed driver with working directory `OUT/<tree>/`, in this order: the wrapper `bin/clang++` and the `link t` words (on ELF `-Wl,--build-id=none`, on COFF `-Wl,/Brepro`); the builder's fixed word `-nostdlib++`; in a sanitized tree the `link-sanitize t` words (`-fsanitize=address,undefined -fno-sanitize-recover=all` and the static C++ ABI and unwinder libraries the sanitizer runtimes need), which take the place of any sanitizer word of the builder's own; a target without a `link-sanitize` record refuses `--sanitize` with `unsupported-target`; the `link-word` records that apply to the target of every module in the image's closure, in global module sequence and record order, without removal of repeats; `-o <image>`; the image's own objects in compile order; the archives of its closure in the reverse of the global module sequence, so that every archive precedes the archives it depends on; and the link texts of its closure in global module sequence and record order (a `.tbd` as written, a `.def` as its import library `OUT/<tree>/implib/<program>/<stem>.lib`). Test images are `OUT/<tree>/test/<program>/<test>/<test>`, tool images `OUT/<tree>/bin/mir-<program>[-<tool>]`; Windows images carry `.exe`. Every output (object, archive, import library, image, stored generator output) is written under a temporary sibling name and renamed into place.

### 3.6 Tests

`seedbuild test <program>... [--filter <word>]` builds the programs' tests for the target and runs each, at most `--jobs` at once and reported in plan order: natively for `x86_64-linux`, and for `aarch64-linux` under `/usr/bin/qemu-aarch64` with `QEMU_LD_PREFIX` set to the seed's AArch64 sysroot and `ASAN_OPTIONS=detect_leaks=0`, because LeakSanitizer needs `ptrace`, which user-mode emulation lacks. Other targets refuse `test` with `unsupported-target`. The filter word, when given, is the test program's one argument. The working directory is the test's image folder and the environment holds exactly `PATH=/usr/bin:/bin`, the emulation variables above, `MIR_TEST_DATA`, the folder `OUT/<tree>/test/<program>/<test>/data/` holding copies of the test's `data` files under their manifest-relative paths, and `MIR_TEST_TMP`, a fresh, empty scratch directory `OUT/<tree>/tmp/<program>.<test>/` for this run, removed after a passing run and kept after a failing one. The builder reports each test program's exit status and its captured output.

### 3.7 Epochs

`seedbuild epochs` writes, for every module, a digest over the module's records as written, the bytes of every file they declare under every condition, the inputs and the tool epoch of its `generate` steps, and the epochs of its parents, so that a module's epoch changes exactly when something its closure can see or link changes.

## 4. Errors

Every validation error is reported as `<manifest>:<line>: <name>: <record>`, with the manifest named relative to `R`, the line counted from 1 (0 for an error of the whole file) and the record as written. Build errors name the block and the source or image, and carry the command and its captured output; the builder reports the first failure of each source.

| Name | Meaning |
|---|---|
| `manifest-missing` | `mir/<program>/mir.manifest` is absent or not a regular file |
| `limit` | a limit of section 2.8 is exceeded |
| `byte-order-mark` | the manifest begins with `EF BB BF` |
| `bad-utf8` | a byte sequence is not UTF-8 |
| `bad-byte` | a control byte, `DEL`, or (outside a comment) a tab or `CR` |
| `bad-space` | a leading, trailing or repeated space |
| `missing-final-lf` | the last line does not end in `LF` |
| `unknown-keyword` | the first word of a record is no keyword |
| `missing-program` | the first record is not `program` |
| `misplaced-record` | a second `program`, a record before the first block, or a record its block does not admit |
| `bad-arguments` | the arguments do not match the record's grammar |
| `bad-name` | a name breaks section 2.1 |
| `bad-path` | a path or output name breaks section 2.1 |
| `bad-extension` | a path or output carries an extension its record does not admit |
| `program-folder-mismatch` | the program name differs from its folder |
| `unknown-program` | the program, or a program named by a reference, is not in the table |
| `program-not-parent` | a reference names a program not admitted as a parent |
| `parent-program-invalid` | a reference reaches a program whose manifest does not validate |
| `qualified-own-program` | a reference qualifies a block of its own manifest |
| `duplicate-name` | two blocks of one manifest share a name |
| `empty-block` | a block lacks the records section 2 requires of it |
| `header-outside-interface` | a header path does not begin with `include/mir/<program>/` |
| `source-in-include` | a source, link or data path begins with `include/` |
| `link-without-os` | a `.tbd` lacks `when os macos` or a `.def` lacks `when os windows` |
| `path-missing` | a path names nothing |
| `path-not-regular` | a path names a directory, a symbolic link or a special file |
| `path-through-link` | a directory component of a path is a symbolic link |
| `path-duplicate` | a path is declared twice, or named twice in one `generate` |
| `path-case-collision` | two declared paths, or two include names, differ only in ASCII case |
| `include-name-collision` | a generated header's include name equals a declared header's |
| `duplicate-output` | two `generate` records of a program name the same output |
| `unknown-block` | a reference names no block |
| `not-a-module` | a `parent` or `uses` names a test or a tool |
| `not-a-tool` | a `generate` names a module or a test |
| `declared-later` | a reference names a block declared after its user |
| `self-parent` | a module names itself as parent |
| `duplicate-reference` | a block names the same parent or used module twice |
| `cycle` | a module reaches itself through its parents |
| `tool-depends-on-user` | a generator's closure holds the generating module or a module after it |
| `tool-not-host-buildable` | a generator has no source for `x86_64-linux` |
| `unsupported-target` | `seed.lock` has no `compile` or `link` record for the target, `--sanitize` meets no `link-sanitize` record, or `test` names a target other than Linux |
| `empty-for-target` | a requested test or tool has no source for the target |
| `compile-failed` | a compile exited non-zero |
| `outside-view` | a compile read a file that is not an entry of its view |
| `generate-failed` | a generator exited non-zero |
| `generate-output-missing` | a generator did not write a declared output |
| `generate-output-extra` | a generator wrote a file it did not declare |
| `archive-failed` | `llvm-ar` exited non-zero |
| `import-library-failed` | `llvm-dlltool` exited non-zero |
| `link-failed` | a link exited non-zero |
| `test-failed` | a test program exited non-zero |

## 5. Worked example: MIR.Core

### 5.1 `mir/core/mir.manifest`

```text
program core

# MIR.Core (planning/briefs/core.md). tools/observe_os.c is compiled by hand
# with a vendor's headers on that vendor's system; it is not built from here.

module base
header include/mir/core/base.hpp
source src/base.cpp

module os
header include/mir/core/os.hpp
header include/mir/core/os_facts_linux_x86_64.hpp
header include/mir/core/os_facts_linux_aarch64.hpp
header include/mir/core/os_facts_macos_x86_64.hpp
header include/mir/core/os_facts_macos_aarch64.hpp
header include/mir/core/os_facts_windows_x86_64.hpp
header include/mir/core/os_facts_windows_aarch64.hpp
source src/os_posix.cpp
source src/os_linux.cpp when os linux
source src/os_macos.cpp when os macos
source src/os_windows.cpp when os windows
source src/os_windows_chkstk_x86_64.S when os windows when arch x86_64
source src/os_windows_chkstk_aarch64.S when os windows when arch aarch64
link os_link_macos.tbd when os macos
link os_link_windows_kernel32.def when os windows
link os_link_windows_ntdll.def when os windows
link-word -nostdlib when os macos
link-word -nostdlib when os windows
link-word -Wl,/entry:mir_entry when os windows
link-word -Wl,/subsystem:console when os windows
parent base

module memory
header include/mir/core/memory.hpp
source src/memory.cpp
parent base
parent os

module containers
header include/mir/core/containers.hpp
source src/containers.cpp
parent base
parent memory

module text
header include/mir/core/text.hpp
source src/text.cpp
parent base

module simd
header include/mir/core/simd.hpp
header include/mir/core/simd_tiers.hpp
source src/simd.cpp
source src/simd_avx2.cpp when arch x86_64
source src/simd_x86_64.S when arch x86_64
parent base
parent os

module hash
header include/mir/core/hash.hpp
source src/hash.cpp
source src/hash_avx2.cpp when arch x86_64
parent base
parent simd

module number
header include/mir/core/number.hpp
source src/number_integer.cpp
source src/number_float.cpp
source src/number_text.cpp
parent base
parent memory
parent text

module thread
header include/mir/core/thread.hpp
source src/thread.cpp
parent base
parent os

module context
header include/mir/core/context.hpp
source src/context.cpp
source src/context_x86_64_sysv.S when arch x86_64
source src/context_x86_64_windows.S when arch x86_64
source src/context_aarch64.S when arch aarch64
source src/context_aarch64_windows.S when arch aarch64
parent base
parent os
parent memory
parent thread

module cli
header include/mir/core/cli.hpp
source src/cli.cpp
parent base
parent os
parent memory
parent containers
parent text

module test
header include/mir/core/test.hpp
source src/test.cpp
parent base
parent os
parent memory
parent containers
parent text

test all
source tests/all.cpp
source tests/base_test.cpp
source tests/os_test.cpp
source tests/memory_test.cpp
source tests/containers_test.cpp
source tests/text_test.cpp
source tests/simd_test.cpp
source tests/hash_test.cpp
source tests/number_test.cpp
source tests/thread_test.cpp
source tests/context_test.cpp
source tests/cli_test.cpp
source tests/test_test.cpp
# each file a test reads at run time follows as data tests/data/<name>
uses base
uses os
uses memory
uses containers
uses text
uses simd
uses hash
uses number
uses thread
uses context
uses cli
uses test

tool core
source tools/main.cpp
uses base
uses os
uses memory
uses containers
uses text
uses simd
uses hash
uses number
uses thread
uses context
uses cli
```

`table_hash` and `Atomic<T>` live in `base`, so `containers` needs no `hash` and the order is the brief's: the global module sequence is `base os memory containers text simd hash number thread context cli test`. The tool `core` is the image `mir-core`. `src/os_posix.cpp` carries no condition and guards its contents with `#if !defined(_WIN32)`; each `src/context_*.S` carries only its architecture and guards its contents with `_WIN32` (System V or AAPCS64 outside it, the Windows conventions inside), since a condition has no disjunction. The link texts lie at the program root.

### 5.2 One source: `src/memory.cpp` for `x86_64-linux`

The closure of `memory` is `memory`, `os`, `base`. Its block view `M = OUT/x86_64-linux/view/core.memory/` holds nine headers and one source, each a symbolic link into `R/mir/core/`:

```text
include/mir/core/base.hpp
include/mir/core/os.hpp
include/mir/core/os_facts_linux_x86_64.hpp
include/mir/core/os_facts_linux_aarch64.hpp
include/mir/core/os_facts_macos_x86_64.hpp
include/mir/core/os_facts_macos_aarch64.hpp
include/mir/core/os_facts_windows_x86_64.hpp
include/mir/core/os_facts_windows_aarch64.hpp
include/mir/core/memory.hpp
core/src/memory.cpp
```

With working directory `M`, and with the `compile x86_64-linux` words as `mir/boot/seed.lock` states them (spelled here from the seed's lock script; the lock is authoritative), the command is:

```text
/home/fable/mir/seed/bin/clang++
  --target=x86_64-unknown-linux-gnu
  --sysroot=/home/fable/mir/seed/sysroots/linux-x64
  -resource-dir=/home/fable/mir/seed/llvm/lib/clang/23
  -Wdate-time -Werror=date-time
  -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics
  -nostdinc -nostdinc++ -ffp-contract=off -fno-fast-math
  -fvisibility=hidden -Wall -Wextra -Werror
  -O2
  -ffile-compilation-dir=/mir
  -I include
  -MD -MF obj/core/src/memory.cpp.d
  -c core/src/memory.cpp
  -o obj/core/src/memory.cpp.o
```

`#include "mir/core/os.hpp"` resolves to `include/mir/core/os.hpp`; `#include "mir/core/text.hpp"` finds no file, because `text` is not in the closure, and the compile fails. The key covers the seed identity, the wrapper's name, these words, and the ten view entries' names and content digests; the object goes to `OUT/store/<key>.o`, the dependency file is checked against the ten entries, and the object becomes the one member `memory.1.o` of `OUT/x86_64-linux/lib/core/memory.a`. Under `--sanitize` the same compile runs in `OUT/x86_64-linux-sanitize/` with `-O1 -g` in place of `-O2` and `-fsanitize=address,undefined -fno-sanitize-recover=all -DMIR_SANITIZE=1` after `-ffile-compilation-dir=/mir`. For `aarch64-linux` the view is the same and only the `compile` words differ; `src/simd_avx2.cpp`, `src/simd_x86_64.S`, `src/hash_avx2.cpp` and the two `src/context_x86_64_*.S` leave their modules and the two `src/context_aarch64*.S` enter. A `.S` source, such as `src/simd_x86_64.S`, compiles as `/home/fable/mir/seed/bin/clang <compile x86_64-linux words> -nostdinc -Wall -Wextra -Werror -I include -MD -MF obj/core/src/simd_x86_64.S.d -c core/src/simd_x86_64.S -o obj/core/src/simd_x86_64.S.o`.

### 5.3 One test: `all` for `x86_64-linux`

The closure of `all` is all twelve modules, so its view `OUT/x86_64-linux/view/core.all/` holds every Core header under `include/` and the thirteen test sources under `core/tests/`. Each test source compiles as in section 5.2. With working directory `OUT/x86_64-linux/`, the link is:

```text
/home/fable/mir/seed/bin/clang++
  --target=x86_64-unknown-linux-gnu
  --sysroot=/home/fable/mir/seed/sysroots/linux-x64
  -resource-dir=/home/fable/mir/seed/llvm/lib/clang/23
  -fuse-ld=lld --rtlib=compiler-rt --unwindlib=none
  -Wl,--build-id=none
  -nostdlib++
  -o test/core/all/all.new
  ../store/<key of tests/all.cpp>.o
  ../store/<key of tests/base_test.cpp>.o
  ...                                       (the other eleven, in record order)
  lib/core/test.a lib/core/cli.a lib/core/context.a lib/core/thread.a
  lib/core/number.a lib/core/hash.a lib/core/simd.a lib/core/text.a
  lib/core/containers.a lib/core/memory.a lib/core/os.a lib/core/base.a
```

and `test/core/all/all.new` is renamed to `test/core/all/all`. No `link` or `link-word` record applies on Linux. Under `--sanitize` the `link-sanitize x86_64-linux` words follow `-nostdlib++`. For `x86_64-windows` the words `-nostdlib -Wl,/entry:mir_entry -Wl,/subsystem:console` follow `-nostdlib++`, the image is `test/core/all/all.exe`, and the import libraries `implib/core/os_link_windows_kernel32.lib` and `implib/core/os_link_windows_ntdll.lib`, made by `llvm-dlltool -m i386:x86-64 -d <def> -l <lib>`, follow the archives; for `aarch64-macos`, `-nostdlib` follows `-nostdlib++` and `R/mir/core/os_link_macos.tbd` follows the archives. `seedbuild test core` runs `test/core/all/all` in its folder with `MIR_TEST_DATA` naming `test/core/all/data/`, which holds the copies of its `data` files, and `MIR_TEST_TMP` naming `OUT/x86_64-linux/tmp/core.all/`; `seedbuild test core --filter hash` passes `hash` as the filter.
