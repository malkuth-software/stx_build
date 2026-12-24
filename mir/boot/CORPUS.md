# The corpus and its oracle

Every program of MIR is judged against the seed on the same pinned inputs. The corpus holds them by content under `~/mir/corpus/` on the build host, `mir/boot/corpus.lock` describes them, and the oracle stores the seed's reference answer to each question by the digest of the seed, the question and its inputs. The harness is `mir/boot/corpus/`: Python 3, standard library only, run as `python3 -I` on the build host. `assemble.py` and `lock.py` run from the yard's mirror of this tree (`~/mir/boot/src/mir/boot/corpus/`); `install.sh` installs `record.py`, `oracle.py` and `corpus_common.py` into `~/mir/bin/corpus/` and the command `~/mir/bin/oracle`. Nothing in it runs on the laptop.

## Inputs

| Input | Records in the lock | Where it comes from |
|---|---|---|
| Every tracked file of STXlib, stx, GUI.Forms, gui_forms_tests and gui_forms_devkit | `repo`, `file` with origin `repo:<name>` | the read-only mirrors `/srv/gf-mirror/current/<name>.git`, cloned over the pack protocol (`--no-local`) into `~/mir/corpus/work/<name>/` and checked out detached at the commit `pins` names |
| Every C and C++ translation unit of those trees, per configuration of `configs`, with the exact seed command that compiled it | `config`, `unit`, `command` | the full build of the configuration with the seed in `~/mir/corpus/build/<repo>/<config>/`, every command recorded by `record.py` |
| Every archive and link command of those builds, and each link's expansion into the linker's own command | `archive`, `link`, `link-expanded` | the same record |
| Files the builds generate and a compile or link reads (generated headers and sources, the stx package's installed headers, version scripts, a provider's test cache) | `file` with origin `generated` | snapshotted by `record.py` from depfiles and link inputs; path relative to `~/mir/corpus/` |
| The libc++, sysroot and compiler resource headers as the units include them | `file` with origin `libcxx`, `sysroot`, `resource` | `~/mir/seed/`, from the depfiles of the pp-tokens answers |
| C conformance programs, once admitted | `file` with origin `conformance`, `conformance <suite> <version> <licence>` | a pinned archive (`corpus/CONFORMANCE.md`) |
| The twelve judge files of the Priroda work | `file` with origin `judge`, `judge <name> <sha256>` | the LLVM 23.1.7 source archive `pins` names |
| MIR's own sources | `mir <path> <sha256>` | `~/mir/<program>/src/mir/` for every mirrored program |

A file any unit reads from outside these roots (a header of the host itself) refuses the index: the seed's sysroot must supply every system header.

## The yard's corpus folder

Everything lies on `/` under `~/mir/corpus/`, never on a tmpfs; the scratch space of builds and of the oracle is `~/mir/corpus/tmp/`.

```text
~/mir/bin/oracle                the oracle command (install.sh); tests reach it as $MIR_ORACLE
~/mir/bin/corpus/               the installed corpus_common.py, record.py, oracle.py
~/mir/corpus/
  work/<repo>/                  a clone at its pin, detached, clean
  work/bin/record-ar            the archiver wrapper: the seed's llvm-ar through record.py
  work/bin/clang-scan-deps      the seed's clang-scan-deps with the seed wrappers' environment
  build/<repo>/<config>/        the full build of one configuration
  build/<repo>/<config>/record  its record file
  provide/<repo>/<config>/      what a consumer configuration needs from a provider (a test cache)
  store/<aa>/<sha256>.zst       every stored file, read-only, zstd-compressed (zstd -19 --long,
                                /usr/bin/zstd), named by the SHA-256 of its uncompressed bytes
  archives/<sha256>             downloaded archives, kept once their digest matches the pin
  index/                        the records assemble.py has established and lock.py joins
    repo/<repo>.repo, .files    the checked-out commit and every tracked file
    units/<repo>/<config>.units the configuration's unit, command, archive, link, link-expanded and generated file records
    units/<repo>/<config>.status  its target, step statuses, wall time and counts
    headers.files               every file preprocessing read
    archive/<name>.records      an archive's admitted files and its conformance or judge records
    mir.records
  answers/<kind>/<key>          the oracle's answer records
  log/<repo>-<config>.log       every configure, build and provide step, appended
  tmp/                          scratch
```

## Order of work

Every step runs on the build host, in this order. The steps that compile (`sources`, `provide`, the oracle) re-execute themselves under `~/mir/bin/slot` unless they already hold a slot, and give every process they start an environment built in full, never the caller's.

1. `mir/boot/corpus/install.sh`.
2. Fill `corpus/pins` with the five commits and the judge archive's SHA-256.
3. `python3 -I assemble.py sources`: clone and check out every pinned tree, check the `lockstep` records, store every tracked file, then build, provide and index each enabled configuration of each repository in `configs` order. GUI.Forms' Release and SDK configurations provide the test cache and SDK that gui_forms_tests and the devkit build against, so those follow in the same run.
4. `oracle batch pp-tokens` and `oracle batch raw-tokens`: the answers of every unit, at the lowest priority.
5. `python3 -I assemble.py headers`, `python3 -I assemble.py archive llvm-project`, `python3 -I assemble.py mir`.
6. `python3 -I lock.py > corpus.lock`, committed as `mir/boot/corpus.lock`.

Each command's exit status is 0 on complete success, 1 when it finished but left a configuration incomplete or an answer rejected (each named on standard output), and 2 on a refused input, which it names on standard error before writing the affected index file.

## Record files

`pins`, `configs`, the record files, the index, the answer records and the lock are line records: UTF-8 text, one record per line ending in a newline, words separated by single spaces, the first word naming the kind. A word is escaped so that it holds no blank: backslash is written `\\`, space `\s`, tab `\t`, newline `\n`, carriage return `\r`, and the empty word `\e`. A line that is empty or begins with `#` is no record (in `pins` and `configs` only).

A stored command is a stored file: its working directory on the first line, then one argument per line, each escaped as a word, each line ending in a newline, every corpus path tokenized (below).

### pins

- `repo <name> <commit>`: a repository and its full commit, in the order the trees are checked out.
- `lockstep <repo> <lock file> <section> <pinned repo>`: the commit in `[section]` of `<repo>/<lock file>` must equal `<pinned repo>`'s pin, so that the corpus compiles each tree against the very trees it pins; `sources` refuses a disagreement before building anything.
- `archive <kind> <name> <version> <licence> <url> <sha256>`: an archive fetched once, checked against the digest and read without extraction; `kind` is `judge` or `conformance`.
- `select <archive> <prefix>` and `exclude <archive> <prefix>`: the member path prefixes a conformance archive admits and refuses (paths below the archive's top folder).

### configs

- `config <repo> <name> <cmake argument>...`: one build configuration, named as the invocation census names it (`notes:studies/mir-invocation-census.md`, sections 2.2 and 2.6), with every CMake option it sets spelled. The tokens `@SEED@`, `@REPO@`, `@BUILD@`, `@WORK@` and `@CORPUS@` stand for the seed, the repository's work tree, the configuration's build tree, the folder of all work trees and the corpus folder.
- `target <repo> <name> <target>`: one of the six declared targets, `x86_64-linux` (the default), `aarch64-linux`, `x86_64-macos`, `aarch64-macos`, `x86_64-windows`, `aarch64-windows`.
- `source <repo> <name> <folder>`: the CMake source folder inside the repository (stx_skia's standalone profiles), the repository's root by default.
- `wait <repo> <name> <reason>...`: listed and not built; the lock leaves it out. The configurations of targets other than x86-64 Linux wait on STXlib's own tools for their sysroot and runtime until the integrator enables them.
- `needs <repo> <name> <path>...`: the configuration is not built until every path exists.
- `provide <repo> <name> <step>...`: what the configuration provides once its build succeeds: `install` runs `cmake --install` into its install prefix; `test-cache` packs the tree with GUI.Forms' `tools/test_cache.py pack` and unpacks the cache into `provide/<repo>/<name>/`. `assemble.py provide <repo> <name>` runs the steps again on an existing build.
- `sanitize <repo> <name>`: the configuration's links also take seed.lock's `link-sanitize` words.

### How a configuration is built

`assemble.py sources` empties the build tree, then runs, with an environment holding only `PATH=~/mir/seed/bin:/usr/bin:/bin`, `HOME`, `LANG` and `LC_ALL` (`C.UTF-8`), `TMPDIR`, `CMAKE_BUILD_PARALLEL_LEVEL`, `MIR_JOBS`, `MIR_SLOT`, `MIR_YARD` and `MIR_RECORD=<repo>/<config>`, and for a Linux target `GUI_FORMS_LLVM_RUNTIME=~/mir/seed/runtimes/<tree>` (which GUI.Forms' toolchain file requires), `PKG_CONFIG_SYSROOT_DIR=~/mir/seed/sysroots/<tree>`, `PKG_CONFIG_LIBDIR=<sysroot>/usr/lib/<triple>/pkgconfig:<sysroot>/usr/share/pkgconfig` and an empty `PKG_CONFIG_PATH` (`<tree>` and `<triple>`: `linux-x64` and `x86_64-linux-gnu`, or `linux-arm64` and `aarch64-linux-gnu`):

```text
cmake --fresh [-C <script> from the record] -S @REPO@[/<source>] -B @BUILD@ -G Ninja
      -DCMAKE_C_COMPILER=~/mir/seed/bin/clang -DCMAKE_CXX_COMPILER=~/mir/seed/bin/clang++
      -DCMAKE_ASM_COMPILER=~/mir/seed/bin/clang
      -DCMAKE_AR=~/mir/corpus/work/bin/record-ar -DCMAKE_RANLIB=~/mir/seed/bin/llvm-ranlib
      -DCMAKE_{C,CXX,ASM}_COMPILER_LAUNCHER=/usr/bin/python3;-I;~/mir/bin/corpus/record.py;compile;--
      -DCMAKE_{C,CXX}_LINKER_LAUNCHER=/usr/bin/python3;-I;~/mir/bin/corpus/record.py;link;--
      -DFETCHCONTENT_FULLY_DISCONNECTED=ON
      -DCMAKE_C_FLAGS=<compile> [record's value]        -DCMAKE_ASM_FLAGS=<compile> [record's value]
      -DCMAKE_CXX_FLAGS=<compile> <compile-cxx> [record's value]
      -DCMAKE_{EXE,SHARED,MODULE}_LINKER_FLAGS=<link> <link-cxx> [<link-sanitize>] [record's value]
      <the record's other arguments>
cmake --build @BUILD@ --parallel $MIR_JOBS -- -k 0
```

`<compile>`, `<compile-cxx>`, `<link>`, `<link-cxx>` and `<link-sanitize>` are the words of seed.lock's records of those kinds for the configuration's target (`mir/boot/SEED.md`, "The command words"), taken as written; the `-cxx` records exist for the Linux targets only, and `<link-sanitize>` is used only in a configuration marked `sanitize`. Compiles never carry a link word, which clang reports unused and the trees built with `-Werror` fail on. A configuration that scans C++ modules names `@WORK@/bin/clang-scan-deps` as `CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS`: a script that runs the seed's own launcher `bin/clang-scan-deps`; the real binary never runs against the host's C++ library. The compiler and linker launchers are the scripts `@WORK@/bin/record-compile` and `record-link`, each one path, because GUI.Forms forwards its launcher variables to the nested stx-package configure and a list would be split there. Network access is impossible: every FetchContent source is a work tree (`FETCHCONTENT_SOURCE_DIR_*` in the record), and a source without one fails the configure. GUI.Forms' configure builds and installs the stx package inside the build tree (`cmake/Stx.cmake`), through the same launchers.

When the build succeeds, the configuration's `provide` steps run; then the record file is indexed. The status file records `target`, `configure <status> <log>`, `build <status> <seconds>` (configure and build wall time), one `provide <step> <status>` per step, and the counts `units`, `archives`, `links`, `probes` (configure-time compiles in CMake's scratch folders, left out), `failed` (commands with a non-zero status, indexed all the same) and `skipped <suffix> <count>` (compiles of sources that are neither C nor C++: assembly, Objective-C++, resources).

### The record file

`record.py <compile|archive|link> -- <program> <argument>...` runs the command with its own standard streams and environment and exits with its status. It then appends to `build/<repo>/<config>/record` one group of lines with `O_APPEND` in one `write` call, so that concurrent commands never interleave a group:

- `<kind> <status> <cwd> <n> <NAME=VALUE>`×n `<program> <argument>...`: the command as run (status 127 when it could not start), its working directory, its environment sorted by name, and its argument vector, as the build wrote them;
- `file <sha256> <size> <path>`: after a successful compile, every file its depfile names, and after a successful link, every input its arguments name (directly, after `=`, inside `-Wl,`, or as an `@` response file), that lies in the build tree and is no object, archive or shared object: stored by content, its path with `@BUILD@`, `@REPO@` and `@SEED@` in place of the roots;
- `link-expanded <status> <cwd> 0 <program> <argument>...`: after a successful link, the last job of the seed driver's `-###` expansion of the same command, the linker's own argument vector.

The environment does not enter any identity: the seed's wrappers run every tool with exactly `PATH` and `LD_LIBRARY_PATH`.

### The index

For each command record (probes left out), with every occurrence of the build tree replaced by `@BUILD@`, of the repository's work tree by `@REPO@`, of the work folder by `@WORK@`, of the corpus folder by `@CORPUS@` and of the seed by `@SEED@` (each only where the path ends at a name boundary), in the working directory and every argument, and the result stored as a command:

- a compile of a C or C++ source (the word after `-c`: `.c`, `.cc`, `.cpp`, `.cxx`, `.c++`, `.C`, `.cppm`, `.ixx`) gives `unit <unit-id> <repo> <config> <path> <source sha256>` and `command <unit-id> <command sha256>`; `path` is the source relative to the repository, or `@BUILD@/...`, `@WORK@/<repo>/...` or `@CORPUS@/...` outside it; a generated source also gives its `file` record;
- an archive command gives `archive <id> <repo> <config> <output> <command sha256>`, the output being its first argument naming a `.a` or `.lib`, or `-` for an MRI script read from standard input;
- a link gives `link <id> <repo> <config> <output> <command sha256>` (the output after `-o`) and, from its expansion, `link-expanded <link-id> <command sha256>`;
- each `file` record of the record file gives `file <sha256> <size> generated <path relative to ~/mir/corpus/>`.

The unit identity is the SHA-256 of the repository, the configuration, the path, the tokenized working directory and each tokenized argument, joined by single NUL bytes. An archive's or link's identity is the same over its kind, repository, configuration, tokenized output, working directory and arguments. Two records with one identity are one.

## corpus.lock

`lock.py` prints the lock only when the index is complete (every pin checked out; every configuration not marked `wait` built with status 0 and indexed; the headers, the judge files and MIR's sources stored; every digest present in the store); otherwise it lists what is missing and prints nothing. Records, sorted by kind in this order and then by byte order of the whole line:

| Record | Meaning |
|---|---|
| `corpus 2` | the format version |
| `seed <identity>` | the `identity` of the seed's `seed.lock` |
| `repo <name> <commit>` | a tree and the commit it was stored at |
| `config <repo> <name> <sha256>` | a configuration and the SHA-256 of its `config` line in `configs`, as written there |
| `unit <unit-id> <repo> <config> <path> <source sha256>` | a translation unit |
| `command <unit-id> <sha256>` | its stored command |
| `archive <id> <repo> <config> <output> <sha256>` | an archive command and its stored command |
| `link <id> <repo> <config> <output> <sha256>` | a link command and its stored command |
| `link-expanded <link-id> <sha256>` | the linker command that link expands to |
| `file <sha256> <size> <origin> <path>` | a stored file: origin `repo:<name>` (path relative to the tree), `libcxx`, `sysroot` or `resource` (relative to `~/mir/seed/`), `generated` (relative to `~/mir/corpus/`), `conformance` (`<suite>/<path in the archive>`) or `judge` (path in the LLVM source tree) |
| `conformance <suite> <version> <licence>` | an admitted suite |
| `judge <name> <sha256>` | a judge file by the name the Priroda judge gives it (`Lex/Lexer.cpp`, ...) |
| `mir <path> <sha256>` | a MIR source, path relative to `~/mir/` (`<program>/src/mir/...`) |
| `measure <kind-or-config> <bytes> <seconds>` | per kind of answer: the compressed size of its answer records and of the distinct stored files they name, and the wall time of producing them; per configuration (`<repo>/<config>`): the compressed size of the distinct stored files its records name, and its configure and build wall time |
| `identity <sha256>` | the SHA-256 of every preceding line but the `measure` lines, each with its newline |

Sizes and times are measured, not budgeted: the first configuration's `measure` records state what one configuration costs, and every later lock states the whole.

## Answers

The oracle answers questions of a stated kind about corpus units and about inputs a test supplies, both by one key.

```text
oracle <kind> [--target T] [--profile c11|c++20] [--command-of <unit-id>] [--again] [<input>...]
oracle batch <kind> [--again] [unit-id...]
```

`~/mir/bin/oracle` is the command; tests call it as `$MIR_ORACLE`, which names it. A request has a kind, a target (default `x86_64-linux`, one of the six declared targets), a profile (default `c++20`) and either inputs, or a corpus unit (`--command-of`). With inputs, the first is the translation unit and the others lie beside it under their base names, in a folder the command names `@INPUT@`; with `--command-of`, the unit's own source and command, or, given inputs, the first input in place of its source. A stored answer is returned without running the seed: its content on standard output and exit status 0, or, for a rejection, which is itself the stored answer, the seed's diagnostics on standard error and exit status 1. A refused request (an unknown option, unit or input) exits 2. A kind specified here but not yet produced is refused with exit status 2 and the message `kind <kind> is specified but not yet produced; ask MIR.Boot`. `batch` answers corpus units (all when none is named), up to `MIR_JOBS` at a time, in the idle scheduling class at nice 19 (and so in the idle I/O class), and prints a summary; `--again` produces stored answers again. The oracle runs the seed under `slot` unless the caller holds one; a stored answer needs no slot.

### The key

The answer to a request is `~/mir/corpus/answers/<kind>/<key>`, where the key is the SHA-256 of the kind, the seed identity, the target, the profile (`-` for a unit's own command), the command's working directory and every argument of its tokenized argument vector, joined by NUL; followed, for each input in order, by NUL, its name, NUL, its length in decimal, NUL and its bytes. The lengths make the boundaries of the inputs part of the key. A corpus unit's input is its source, read from the store.

### The answer record

`answers/<kind>/<key>` is a record file, written under a temporary name and renamed once everything it names is stored: `answer 1`, `kind`, `key`, `seed`, `target`, `profile`, `unit` (or `-`), `repo` and `config` (or `-`), `command <sha256 of the stored command>`, `input <name> <sha256> <size>` per input, `status <run> <exit status>` per seed run, `content <sha256> <size>` (or `content - 0` when rejected), `diagnostics <sha256> <size>`, `depfile <sha256> <size>` (pp-tokens), `tokens <count>`, `seconds <wall time>`, and `result accepted` or `result rejected <reason>`. The content, diagnostics, depfile, inputs and command are stored files, so identical answers are stored once.

### Seed runs

Every run of the seed uses the request's command with its tokens resolved, without `-c`, without `-o <file>` and without its dependency-output words (`-MD`, `-MMD`, `-MP`, `-M`, `-MM`, `-MG`, `-MF`, `-MT`, `-MQ`, `-MJ` and their arguments), in the command's working directory, with the environment `PATH=/usr/bin:/bin LC_ALL=C`. A run that exceeds 1800 seconds has status 124.

A profile request's command is the profile's driver (`~/mir/seed/bin/clang` with `-x c -std=c11` for `c11`, `~/mir/seed/bin/clang++` with `-x c++ -std=c++20` for `c++20`), the target's `compile` words (with `compile-cxx` for pp-tokens in C++, `-nostdinc` for raw-tokens), the language words and the first input.

### The token dump

pp-tokens and raw-tokens read the seed's own token stream on standard error, one line per token: `<kind><spaces>'<escaped spelling>'<spaces>Loc=<file:line:column>`, then optional flags. The kind is clang's token name (`identifier`, `l_paren`, a keyword's own spelling; raw `raw_identifier`, `hash`, `comment`, `numeric_constant`, `string_literal`, ...). The spelling is C-escaped: `\"` for `"`, `\\` for a backslash, `\n` and `\t` for newline and tab, and `\ooo` (three octal digits) for every other non-printable byte and every byte at or above 0x80; a single quote is not escaped. The preprocessed dump ends with `eof` and an empty spelling; the raw dump has no `eof` record and ends with the seed's output.

Parse rule: the kind is the first field; the spelling runs from the first `'` after it to the leftmost `'` that is followed by one or more spaces and `Loc=<`. The escapes `\"`, `\\`, `\'`, `\n`, `\t`, `\r`, `\a`, `\b`, `\f`, `\v` and `\ooo` are decoded to the bytes they stand for; any other escape rejects the request (`malformed-dump`). The rule has one ambiguity: a token whose spelling holds a `'` followed by spaces and `Loc=<` is cut at that quote. Such a cut leaves a second `'` + spaces + `Loc=<` later on the line, so a line holding two rejects the request (`ambiguous-dump`) instead of recording a wrong spelling. A line that is no record is a diagnostic. A dump without its `eof` rejects the request (`no-eof`). A spelling in an answer is written with a backslash as `\\` and a newline as `\n`, every other byte raw.

### pp-tokens

The token sequence after preprocessing. Runs: `-E -MD -MF <depfile>` (the depfile is stored and is what `assemble.py headers` reads), then, if it succeeds, `-Xclang -dump-tokens -fsyntax-only -w`; `-w` keeps warnings out of the stream and changes no token. Normal form: one line per preprocessing token in stream order, its spelling. Line markers, whitespace, flags and locations are dropped; `#pragma` and `_Pragma` produce no tokens; a token without a spelling (an annotation token) is written as `@<kind>`, which no spelling can be. Rejections: `preprocess-status`, `tokens-status`, `malformed-dump`, `ambiguous-dump`, `no-eof`.

Test cases of the normal form (dumped spelling, then the answer line; `<TAB>` and `<0x01>` stand for those raw bytes):

| Source token | Dumped spelling | Answer line |
|---|---|---|
| `café` (UTF-8) | `caf\303\251` | `café` (the bytes `63 61 66 C3 A9`) |
| `R"(A<TAB>B<0x01>C)"` | `R\"(A\tB\001C)\"` | `R"(A<TAB>B<0x01>C)"` |
| `u8"\q"` | `u8\"\\q\"` | `u8"\\q"` |
| `'x'` | `'x'` (the dumped field reads `''x''`) | `'x'` |
| a raw string literal holding a newline | `...\n...` | `...\n...` (the newline written `\n`) |
| `"a'  Loc=<b"` | ambiguous | the request is rejected `ambiguous-dump` |

### raw-tokens

The token sequence of the lexer before preprocessing, per profile: the profile command with `-Xclang -dump-raw-tokens -fsyntax-only` (for a corpus unit, the profile of its language: `c11` for `.c`, `c++20` otherwise, over its source). Normal form: one line per token, `<kind> <line> <column> <spelling>`, line and column from `Loc=<file:line:column>`; comments are kept; `unknown` tokens whose spelling consists only of space, tab, vertical tab, form feed, carriage return and newline are dropped; the stream ends with the seed's output (the raw dump writes no `eof`; one, if present, is not written). Rejections: `raw-status`, `malformed-dump`, `ambiguous-dump`.

### Kinds specified, not yet produced

Each kind below has its normal form and seed route fixed here; the oracle refuses it until it is produced. ast-json and object answers are produced only for file lists the requesting program names.

| Kind | Question | Seed route | Normal form |
|---|---|---|---|
| `diagnostics-text` | the seed's rendered diagnostics of an input | the command with `-fsyntax-only -fno-color-diagnostics` | the diagnostics text with the inputs' folder written `@INPUT@`, then a final line `exit <status>` |
| `ast-json` | the syntax tree in the harness projection (`notes:studies/mir-plugin-capabilities.md`, 5.1) | the command with `-fsyntax-only -Wno-everything -Xclang -ast-dump=json`, streamed | one projected node per line (kind, file, begin and end byte offsets, in_macro, name, a unit-local identity, qualified, target, target_kind, opcode, postfix, arrow, value, type, constant, implicit, access, tag, definition, roles, arguments, writes, parameters, children by identity), templates as their pattern, implicit casts and temporaries seen through, attribute, type, implicit-declaration and default-argument nodes dropped |
| `record-layout` | the layout of every record an input defines | the command with `-fsyntax-only -Xclang -fdump-record-layouts-complete` | per record its name, size, alignment, and per field or base its offset in bits, size and kind, one record per line |
| `mangled-names` | the names an input's object defines and uses | the command with `-c`, then `llvm-nm -P` over the object | `<name> <type letter>` per symbol, sorted by byte order |
| `float-literal-bits` | the bits the seed gives each floating literal | a generated input `const <type> v[] = { <literals> };` compiled with `-c`, the `.rodata` bytes extracted with `llvm-objcopy -O binary --only-section=.rodata` | `<type> <literal> <bits in hexadecimal>` per literal, in input order |
| `asm-encode` | the bytes of instruction text | `clang -c -x assembler` with the target's compile words, then the object's `.text` bytes from `llvm-objcopy -O binary --only-section=.text` | the `.text` bytes in lower-case hexadecimal on one line (one instruction per input gives one instruction's encoding) |
| `disasm` | the accepted form of a byte string | the bytes assembled as `.byte` directives with `clang -c -x assembler`, then `llvm-objdump -d --triple=<triple>` | per decoded instruction `<offset> <bytes> <text>`, whitespace in the text collapsed to single spaces; `<unknown>` written as `invalid` |
| `object` | the seed's object of an input, per target | the command with `-c -o <object>` for the target | the object's bytes |
| `object-dump` | the object fields MIR.Object compares | `llvm-readelf` for ELF; for Mach-O and COFF `llvm-readobj`, for which the seed has no wrapper yet | per section its name, type, flags, size, alignment and content digest; per symbol its name, binding, type, section, value and size; per relocation its section, offset, type, symbol and addend; one record per line in emission order |
| `arg-placement` | where each argument of a generated signature travels, per convention | a generated caller passing each argument a distinct constant to an external callee, compiled with `-S -O1` for the target | `<argument index> <location>` per argument, the location a register name or `stack+<byte offset>` |
| `link` | the seed's link of a recorded link command, per route | the recorded command, or the given objects with the target's `link` words | `exit <status>` and the image's object-dump normal form |
| `run` | a linked program's output and exit status on a named run host | `~/mir/bin/run-on <host> <program> [inputs...] [-- arguments...]` | `exit <status>`, then the program's standard output; its standard error as the diagnostics |
