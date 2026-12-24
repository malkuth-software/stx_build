# The corpus and its oracle

Every program of MIR is judged against the seed on the same pinned inputs. The corpus holds them by content under `~/mir/corpus/` on the build host, `mir/boot/corpus.lock` describes them, and the oracle harness stores the seed's reference answer for each input by the digest of the seed, the input and its command. The harness is `mir/boot/corpus/`: Python 3, standard library only, run as `python3 -I` on the build host from the yard's mirror of this tree (`~/mir/boot/src/mir/boot/corpus/`). Nothing in it runs on the laptop.

## Inputs

| Input | Origin in the lock | Where it comes from |
|---|---|---|
| Every tracked file of STXlib, stx, GUI.Forms, gui_forms_tests and gui_forms_devkit | `repo:<name>` | the read-only mirrors `/srv/gf-mirror/current/<name>.git`, cloned with `--no-hardlinks` into `~/mir/corpus/work/<name>/` and checked out detached at the commit `pins` names |
| Every translation unit of those trees, per build configuration of `configs`, with the exact seed command that compiles it | `unit`, `command` | the compilation database of the configuration, configured with CMake and Ninja in `~/mir/corpus/configure/<repo>/<config>/` with the seed as compiler |
| Files a configure or a generator writes and a unit reads (generated headers and sources, the stx package's installed headers, a provider's test cache) | `generated` | the configure trees and `~/mir/corpus/provide/`, recorded by their path relative to `~/mir/corpus/` |
| The libc++ headers as the units include them | `libcxx` | `~/mir/seed/runtimes/`, from the preprocessing depfiles |
| The sysroot headers as the units include them | `sysroot` | `~/mir/seed/sysroots/`, from the depfiles |
| The compiler's resource headers as the units include them | `resource` | `~/mir/seed/llvm/lib/clang/`, from the depfiles |
| C conformance programs, once admitted | `conformance`, and `conformance <suite> <version> <licence>` | a pinned archive (`corpus/CONFORMANCE.md`) |
| The twelve judge files of the Priroda work | `judge`, and `judge <name> <sha256>` | the LLVM 23.1.7 source archive `pins` names |
| MIR's own sources | `mir <path> <sha256>` | `~/mir/<program>/src/mir/` for every mirrored program |

A file any unit reads from outside these roots (a header of the host itself) refuses the index: the seed's sysroot must supply every system header.

## The yard's corpus folder

```text
~/mir/corpus/
  work/<repo>/                 a clone at its pin, detached, clean
  configure/<repo>/<config>/   the configured tree of one configuration (compile_commands.json, generated files)
  provide/<repo>/<config>/     what a consumer configuration needs from a fully built provider
  store/<aa>/<sha256>          every stored file, read-only, named by its SHA-256 (aa: its first two hex digits)
  archives/<sha256>            downloaded archives, kept once their digest matches the pin
  index/                       the records assemble.py has established and lock.py joins
    repo/<repo>.repo, .files   the checked-out commit and every tracked file
    units/<repo>/<config>.units, .status
    headers.files              every file preprocessing read
    archive/<name>.records     an archive's admitted files and its conformance or judge records
    mir.records
  answers/pp/                  the preprocessing answers
  log/<repo>-<config>.log      every configure and generator run, appended
  tmp/                         the builds' and the oracle's scratch space
```

## Order of work

Every step runs on the build host, in this order. The steps that compile (`sources`, `provide`) and the oracle re-execute themselves under `~/mir/bin/slot` unless they already hold a slot.

1. Fill `corpus/pins` with the five commits and the judge archive's SHA-256.
2. `python3 -I assemble.py sources`: clone and check out every pinned tree, check the `lockstep` records, store every tracked file, then configure and index each configuration of each repository. Configurations whose `needs` are absent are recorded as waiting.
3. `python3 -I assemble.py provide gui_forms Release` and `python3 -I assemble.py provide gui_forms SDK`: the full GUI.Forms builds that gui_forms_tests and the devkit compile against (below). Then `python3 -I assemble.py sources gui_forms_tests gui_forms_devkit`.
4. `python3 -I oracle.py pp`: the preprocessing answer of every unit, at the lowest priority.
5. `python3 -I assemble.py headers`, `python3 -I assemble.py archive llvm-project`, `python3 -I assemble.py mir`.
6. `python3 -I lock.py > corpus.lock`, committed as `mir/boot/corpus.lock`.

Each command's exit status is 0 on complete success, 1 when it finished but left a configuration unindexed or a unit rejected (each named on standard output), and 2 on a refused input, which it names on standard error before writing the affected index file.

## Record files

`pins`, `configs`, the index, the `.meta` files and the lock are line records: UTF-8 text, one record per line ending in a newline, words separated by single spaces, the first word naming the kind. A word is escaped so that it holds no blank: backslash is written `\\`, space `\s`, tab `\t`, newline `\n`, carriage return `\r`, and the empty word `\e`. A line that is empty or begins with `#` is no record (in `pins` and `configs` only; the lock and the index hold none).

### pins

- `repo <name> <commit>`: a repository and its full commit, in the order the trees are checked out.
- `lockstep <repo> <lock file> <section> <pinned repo>`: the commit in `[section]` of `<repo>/<lock file>` must equal `<pinned repo>`'s pin. GUI.Forms' `stx.lock` names stx and stx's `stxlib.lock` names STXlib, so the corpus compiles each tree against the very trees it pins; `sources` refuses a disagreement before configuring anything.
- `archive <kind> <name> <version> <licence> <url> <sha256>`: an archive fetched once, checked against the digest and read without extraction; `kind` is `judge` or `conformance`.
- `select <archive> <prefix>`: a member path prefix a conformance archive admits (paths below the archive's top folder).

### configs

- `config <repo> <name> <cmake argument>...`: one build configuration on x86-64 Linux, named as the invocation census names it (`notes:studies/mir-invocation-census.md`, sections 2.2 and 2.6), with every CMake option it sets spelled. The tokens `@SEED@`, `@REPO@`, `@BUILD@`, `@WORK@` and `@CORPUS@` stand for the seed, the repository's work tree, the configuration's configure tree, the folder of all work trees and the corpus folder.
- `needs <repo> <name> <path>...`: the configuration is not configured until every path exists.
- `provide <repo> <name> <step>...`: what `assemble.py provide` makes from the configuration: `install` builds the tree in full and installs it into its install prefix; `test-cache` packs it with GUI.Forms' `tools/test_cache.py pack` and unpacks the cache into `provide/<repo>/<name>/`.

### How a configuration is configured

`assemble.py sources` runs, with an environment holding only `PATH=~/mir/seed/bin:/usr/bin:/bin`, `HOME`, `LANG` and `LC_ALL` (`C.UTF-8`), `TMPDIR`, `GUI_FORMS_LLVM_RUNTIME=~/mir/seed/runtimes/linux-x64` (which GUI.Forms' toolchain file requires), `CMAKE_BUILD_PARALLEL_LEVEL`, `MIR_JOBS` and `MIR_SLOT`:

```text
cmake --fresh [-C <script> from the record] -S @REPO@ -B @BUILD@ -G Ninja
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
      -DCMAKE_C_COMPILER=~/mir/seed/bin/clang -DCMAKE_CXX_COMPILER=~/mir/seed/bin/clang++
      -DCMAKE_ASM_COMPILER=~/mir/seed/bin/clang -DCMAKE_AR=~/mir/seed/bin/llvm-ar -DCMAKE_RANLIB=~/mir/seed/bin/llvm-ranlib
      -DFETCHCONTENT_FULLY_DISCONNECTED=ON
      -DCMAKE_C_FLAGS=<compile words> [record's value]        -DCMAKE_ASM_FLAGS=<compile words> [record's value]
      -DCMAKE_CXX_FLAGS=<compile words> <C++ compile words> [record's value]
      -DCMAKE_{EXE,SHARED,MODULE}_LINKER_FLAGS=<link words> <C++ link words> [record's value]
      <the record's other arguments>
```

The words are seed.lock's `prefix x86_64-linux` and `prefix-cxx x86_64-linux` records, each word placed by its kind: target, sysroot, resource directory and `-stdlib=` in both compiles and links; include, define, warning, `-f` and `-m` words in compiles only; `-fuse-ld=`, `--rtlib=`, `--unwindlib=`, `-Wl,`, `-L`, `-l` and the other driver link words in links only, so that no compile carries a word clang reports unused, which fails the trees built with `-Werror`. A word of no known kind refuses the configuration (`assemble.py`, `word_class`). Network access is impossible: every FetchContent source is a work tree (`FETCHCONTENT_SOURCE_DIR_*` in the record), and a source without one fails the configure.

After the configure, `ninja -k 0` builds the custom-command outputs of the graph whose names a compile can read (headers, textual includes and sources by suffix) and nothing else, which builds the host tools that generate them; a failure is recorded and the units that need the missing file are rejected by the oracle, never dropped. GUI.Forms' configure itself builds and installs the stx package inside the configure tree (`cmake/Stx.cmake`), so each GUI.Forms configuration compiles stx and STXlib once.

gui_forms_tests and the devkit never compile GUI.Forms: the tests link a packed GUI.Forms test cache and the devkit an installed SDK. Their configurations therefore `need` a provider, which `assemble.py provide` builds in full from a GUI.Forms configuration; it is the only full build the corpus makes, and it is explicit.

### Units

For every entry of the configuration's `compile_commands.json` (whose working directory must be the configure tree, where the oracle runs every unit), the index records:

- `unit <unit-id> <repo> <config> <path> <source sha256>`: `path` is the source's path relative to the repository, or `@BUILD@/...`, `@WORK@/<repo>/...` or `@CORPUS@/...` for a source outside it;
- `command <unit-id> <argument>...`: the argument vector, from the entry's `arguments`, or its `command` split by POSIX shell rules, with every occurrence of the configure tree replaced by `@BUILD@`, of the repository's work tree by `@REPO@`, of the work folder by `@WORK@` and of the corpus folder by `@CORPUS@` (each only where the path ends at a name boundary). The seed's paths stay as seed.lock spells them.

The unit identity is the SHA-256 of the repository, the configuration, the path and each argument of the tokenized vector, joined by single NUL bytes with no trailing NUL. Two entries with one identity are one unit.

## corpus.lock

`lock.py` prints the lock only when the index is complete (every pin checked out, every configuration indexed, the headers, the judge files and MIR's sources stored, every digest present in the store); otherwise it lists what is missing and prints nothing. Records, sorted by kind in this order and then by byte order of the whole line:

| Record | Meaning |
|---|---|
| `corpus 1` | the format version |
| `seed <identity>` | the `identity` of `mir/boot/seed.lock` |
| `repo <name> <commit>` | a tree and the commit it was stored at |
| `config <repo> <name> <sha256>` | a configuration and the SHA-256 of its `config` line in `configs`, as written there |
| `unit <unit-id> <repo> <config> <path> <source sha256>` | a translation unit |
| `command <unit-id> <argument>...` | its tokenized argument vector |
| `file <sha256> <size> <origin> <path>` | a stored file: origin `repo:<name>` (path relative to the tree), `libcxx`, `sysroot` or `resource` (path relative to `~/mir/seed/`), `generated` (relative to `~/mir/corpus/`), `conformance` (`<suite>/<path in the archive>`) or `judge` (path in the LLVM source tree) |
| `conformance <suite> <version> <licence>` | an admitted suite |
| `judge <name> <sha256>` | a judge file by the name the Priroda judge gives it (`Lex/Lexer.cpp`, ...) |
| `mir <path> <sha256>` | a MIR source, path relative to `~/mir/` (`<program>/src/mir/...`) |
| `identity <sha256>` | the SHA-256 of every preceding line, each with its newline |

## Answers

Each kind of answer has one normal form, one producing command and one key: the SHA-256 of the kind's name, NUL, the seed identity, NUL, the unit identity. An answer lives at `~/mir/corpus/answers/<kind>/<key>`, beside `<key>.meta` (line records, written last, so that a `.meta` names a complete answer) and `<key>.diag` (the seed's diagnostics, raw). A unit the seed rejects has a `.meta` with `result rejected <reason>`, its diagnostics, and no answer; it is never skipped. Answers are produced through `slot`, in the idle scheduling class at nice 19 (and so in the idle I/O class), up to `MIR_JOBS` units at a time; an answer whose `.meta` exists is kept unless the command is given `--again`.

### Preprocessing tokens (`pp`)

Command: `python3 -I oracle.py pp [--again] [unit-id...]` (every indexed unit when none is named).

For each unit, with the tokens of its command resolved and the configure tree as working directory and the environment `PATH=/usr/bin:/bin LC_ALL=C`:

1. The preprocessing run: the command without `-c`, without `-o <file>` and without its dependency-output words (`-MD`, `-MMD`, `-MP`, `-M`, `-MM`, `-MG`, `-MF`, `-MT`, `-MQ`, `-MJ` and their arguments), followed by `-E -MD -MF <depfile>`. Its depfile is kept as `<key>.d` and is what `assemble.py headers` reads; its text is kept as `<key>.i` only when the unit is rejected.
2. The token run: the same command with `-Xclang -dump-tokens -fsyntax-only -w` in place of `-E -MD -MF <depfile>`. The seed prints the token stream after preprocessing on standard error, one record per token: the token's kind, a space, its spelling between single quotes, a tab, its flags (`[StartOfLine]`, `[LeadingSpace]`, `[ExpandDisabled]`, `[UnClean='...']`), a tab and `Loc=<...>`. `-w` keeps warnings out of that stream; it changes no token.

Normal form: one line per preprocessing token, in stream order, holding the token's exact spelling as the seed reports it: from the first quote after the kind to the quote that precedes the tab before the flags, with a backslash written `\\` and a newline written `\n`, and nothing else escaped. Line markers, whitespace, flags and locations are dropped. The closing `eof` record is not a token: it must be present, and a dump without it rejects the unit. A token without a spelling (an annotation token) is written as `@<kind>`, which no spelling can be. The token sequence is the seed's own: a pragma its preprocessor does not handle leaves no token.

`.meta` records: `pp 1`, `key`, `unit`, `repo`, `config`, `path`, `seed`, `command <the preprocessing run's arguments>`, `status-preprocess <exit status>`, `status-tokens <exit status, -1 when not run>`, `tokens <count>`, `answer <sha256 of the answer, or ->`, and `result accepted` or `result rejected <preprocess-status|tokens-status|malformed-dump|no-eof>`. A run that exceeds 1800 seconds has status 124.

### Answers not yet requested

Each gets its own section here, with its normal form and command, when the program that needs it asks:

- syntax tree dumps;
- record layouts;
- mangled names;
- objects;
- the output and exit code of linked programs (the conformance programs among them).
