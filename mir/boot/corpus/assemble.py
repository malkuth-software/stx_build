"""assemble.py: gather the corpus's pinned inputs into the store and the index.

Runs on the build host only (`python3 -I assemble.py <command> ...`), from the yard's mirror of
this tree, after install.sh has installed the launcher. mir/boot/CORPUS.md gives the order of the
commands and every format named here.

  sources [repo...]      clone each pinned repository from its mirror, store every tracked file,
                         then build each of its enabled configurations (configs) in full with
                         the seed in $MIR_YARD/corpus/build/<repo>/<config>/, every compile,
                         archive and link recorded by record.py; run the configuration's provide
                         steps; index its units, archives, links and expanded links
  provide <repo> <config>  run a built configuration's provide steps again
  headers                after `oracle batch pp-tokens`: store every file a unit's preprocessing
                         read, from the depfiles the oracle stored
  archive <name>         fetch the archive a pins `archive` record names, check its digest, and
                         store the members it admits (conformance suites, the judge files)
  mir                    store MIR's own sources as mirrored under $MIR_YARD/<program>/src/mir/

Every command writes only under $MIR_YARD/corpus/ and reads the mirrors, the seed and the mirrored
harness. `sources` and `provide` compile, so they re-execute themselves under the yard's `slot`;
every configure and build they start gets an environment built here in full, never the caller's.

Failure: a refused input (an unfilled pin, a pin that disagrees with a lockstep lock, a dirty work
tree, a path outside the corpus) stops the command with a named failure before it writes the
affected index file. A configuration whose configure or build fails is recorded in its status
file with the log's path and indexed as far as its record file goes; the command goes on to the
next configuration and exits 1 at the end.
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

DEFAULT_TARGET: str = 'x86_64-linux'
# The C and C++ sources a unit may have; any other compile (assembly, Objective-C++, resources)
# is counted in the status file and left out of the units.
UNIT_SUFFIXES: tuple[str, ...] = ('.c', '.cc', '.cpp', '.cxx', '.c++', '.C', '.cppm', '.ixx')
ARCHIVE_SUFFIXES: tuple[str, ...] = ('.a', '.lib')
PROBE_MARKS: tuple[str, ...] = ('/CMakeFiles/CMakeScratch', '/CMakeFiles/CMakeTmp')
# Per Linux target: the seed's runtime and sysroot tree name and the sysroot's multiarch triple.
# GUI.Forms' toolchain file requires the runtime as GUI_FORMS_LLVM_RUNTIME; pkg-config must read
# the sysroot's .pc files and prefix their paths with the sysroot.
LINUX_TREES: dict[str, tuple[str, str]] = {'x86_64-linux': ('linux-x64', 'x86_64-linux-gnu'),
                                           'aarch64-linux': ('linux-arm64', 'aarch64-linux-gnu')}
# The twelve judge files of the Priroda work (bootstrap/tally/tally.py on the layout branch), by
# the name tally gives them and their path in the LLVM source archive after its top folder.
JUDGE_FILES: tuple[tuple[str, str], ...] = (
    ('Lex/Lexer.cpp', 'clang/lib/Lex/Lexer.cpp'),
    ('Lex/PPExpressions.cpp', 'clang/lib/Lex/PPExpressions.cpp'),
    ('Basic/Diagnostic.cpp', 'clang/lib/Basic/Diagnostic.cpp'),
    ('Parse/ParseExpr.cpp', 'clang/lib/Parse/ParseExpr.cpp'),
    ('CodeGen/CGExpr.cpp', 'clang/lib/CodeGen/CGExpr.cpp'),
    ('Support/APInt.cpp', 'llvm/lib/Support/APInt.cpp'),
    ('Analysis/ValueTracking.cpp', 'llvm/lib/Analysis/ValueTracking.cpp'),
    ('IR/Verifier.cpp', 'llvm/lib/IR/Verifier.cpp'),
    ('CodeGen/MachineScheduler.cpp', 'llvm/lib/CodeGen/MachineScheduler.cpp'),
    ('AST/Decl.cpp', 'clang/lib/AST/Decl.cpp'),
    ('Sema/SemaStmt.cpp', 'clang/lib/Sema/SemaStmt.cpp'),
    ('MC/MCAssembler.cpp', 'llvm/lib/MC/MCAssembler.cpp'),
)
ARCHIVE_LIMIT: int = 4 * 1024 * 1024 * 1024
MEMBER_LIMIT: int = 256 * 1024 * 1024


# ---------------------------------------------------------------------------------------------
# pins and configs

class Pins:
    """The pins file: repositories in order, lockstep checks, archives and their selections."""

    def __init__(self) -> None:
        self.repos: list[str] = []
        self.commits: dict[str, str] = {}
        self.lockstep: list[tuple[str, str, str, str]] = []
        self.archives: dict[str, list[str]] = {}
        self.selections: dict[str, list[str]] = {}
        self.exclusions: dict[str, list[str]] = {}


def read_pins(places: common.Places) -> Pins:
    pins: Pins = Pins()
    record: list[bytes]
    for record in common.read_records(places.pins):
        words: list[str] = []
        word: bytes
        for word in record:
            words.append(common.word_text(word))
        if words[0] == 'repo' and len(words) == 3:
            pins.repos.append(words[1])
            pins.commits[words[1]] = words[2]
        elif words[0] == 'lockstep' and len(words) == 5:
            pins.lockstep.append((words[1], words[2], words[3], words[4]))
        elif words[0] == 'archive' and len(words) == 7:
            pins.archives[words[2]] = words[1:]
        elif words[0] == 'select' and len(words) == 3:
            pins.selections.setdefault(words[1], []).append(words[2])
        elif words[0] == 'exclude' and len(words) == 3:
            pins.exclusions.setdefault(words[1], []).append(words[2])
        else:
            common.fail('pins: unknown record ' + ' '.join(words))
    return pins


class Config:
    """One `config <repo> <name> <cmake arguments...>` record and what the configs file says
    about it: `target` (default x86_64-linux), `source` (the CMake source folder inside the
    repository, default its root), `wait` (not built; the reason), `needs` (paths that must exist
    first), `provide` (steps it serves), `sanitize` (its links take seed.lock's link-sanitize
    words)."""

    def __init__(self, repo: str, name: str, arguments: list[str], line: bytes) -> None:
        self.repo: str = repo
        self.name: str = name
        self.arguments: list[str] = arguments
        self.line: bytes = line
        self.target: str = DEFAULT_TARGET
        self.source: str = ''
        self.wait: str = ''
        self.needs: list[str] = []
        self.provides: list[str] = []
        self.sanitize: bool = False


CONFIG_RECORDS: tuple[str, ...] = ('target', 'source', 'wait', 'needs', 'provide', 'sanitize')


def read_configs(places: common.Places) -> list[Config]:
    configs: list[Config] = []
    by_key: dict[tuple[str, str], Config] = {}
    raw: bytes
    for raw in places.configs.read_bytes().split(b'\n'):
        record: list[bytes] = common.parse_line(raw)
        if not record:
            continue
        words: list[str] = []
        word: bytes
        for word in record:
            words.append(os.fsdecode(word))
        if words[0] == 'config' and len(words) >= 3:
            config: Config = Config(words[1], words[2], words[3:], raw)
            if (config.repo, config.name) in by_key:
                common.fail('configs: ' + config.repo + ' ' + config.name + ' is declared twice')
            by_key[(config.repo, config.name)] = config
            configs.append(config)
            continue
        if len(words) < 3 or words[0] not in CONFIG_RECORDS:
            common.fail('configs: unknown record ' + ' '.join(words))
        owner: Config | None = by_key.get((words[1], words[2]))
        if owner is None:
            common.fail('configs: ' + words[0] + ' names ' + words[1] + ' ' + words[2] + ' before its config')
        if words[0] == 'target' and len(words) == 4 and words[3] in common.TARGETS:
            owner.target = words[3]
        elif words[0] == 'source' and len(words) == 4 and '..' not in words[3].split('/'):
            owner.source = words[3]
        elif words[0] == 'wait' and len(words) >= 4:
            owner.wait = ' '.join(words[3:])
        elif words[0] == 'needs' and len(words) >= 4:
            owner.needs.extend(words[3:])
        elif words[0] == 'provide' and len(words) >= 4:
            owner.provides.extend(words[3:])
        elif words[0] == 'sanitize' and len(words) == 3:
            owner.sanitize = True
        else:
            common.fail('configs: malformed record ' + ' '.join(words))
    return configs


def resolve_tokens(places: common.Places, repo: str, config: str, text: str) -> str:
    """The configs file's tokens: @SEED@, @BUILD@, @REPO@, @WORK@, @CORPUS@."""
    tokens: common.PathTokens = common.PathTokens(places, repo, config)
    resolved: str = tokens.resolve(text)
    return resolved


# ---------------------------------------------------------------------------------------------
# The configure command and its environment

FLAG_VARIABLES: dict[str, str] = {
    'CMAKE_C_FLAGS': 'c', 'CMAKE_ASM_FLAGS': 'c', 'CMAKE_CXX_FLAGS': 'cxx',
    'CMAKE_EXE_LINKER_FLAGS': 'link', 'CMAKE_SHARED_LINKER_FLAGS': 'link', 'CMAKE_MODULE_LINKER_FLAGS': 'link',
}


def launcher(places: common.Places, kind: str) -> str:
    """The CMake launcher for one kind of command: one wrapper script, a single path, so that a
    project forwarding its launcher variables to a nested configure (GUI.Forms' stx package)
    passes one word and not a list."""
    value: str = str(places.wrappers / ('record-' + kind))
    return value


def configure_command(places: common.Places, seed: common.SeedLock, config: Config) -> list[str]:
    """The cmake command for one configuration: the seed as every compiler, every compile and
    link through record.py and every archive through record-ar; seed.lock's words for the
    configuration's target first in each flag variable, ahead of the configuration's own value of
    it (C and assembler compiles `compile`, C++ compiles `compile` and `compile-cxx`, every link
    `link` and `link-cxx`, and `link-sanitize` after them in a configuration marked `sanitize`; the
    -cxx records exist for the Linux targets only); then the configuration's other arguments,
    initial-cache scripts (-C) first."""
    target: str = config.target
    compile_words: list[str] = seed.command_words('compile', target)
    link_words: list[str] = list(seed.command_words('link', target))
    link_words.extend(seed.optional_words('link-cxx', target))
    if config.sanitize:
        link_words.extend(seed.command_words('link-sanitize', target))
    cxx_words: list[str] = list(compile_words)
    cxx_words.extend(seed.optional_words('compile-cxx', target))
    seeded: dict[str, list[str]] = {'c': compile_words, 'cxx': cxx_words, 'link': link_words}
    given: dict[str, str] = {}
    initial: list[str] = []
    others: list[str] = []
    arguments: list[str] = []
    argument: str
    for argument in config.arguments:
        arguments.append(resolve_tokens(places, config.repo, config.name, argument))
    index: int = 0
    while index < len(arguments):
        argument = arguments[index]
        if argument == '-C':
            if index + 1 >= len(arguments):
                common.fail('configs: ' + config.repo + ' ' + config.name + ': -C lacks its file')
            initial.extend(['-C', arguments[index + 1]])
            index += 2
            continue
        matched: bool = False
        variable: str
        spelling: str
        for variable in FLAG_VARIABLES:
            for spelling in ('-D' + variable + '=', '-D' + variable + ':STRING='):
                if argument.startswith(spelling):
                    given[variable] = argument[len(spelling):]
                    matched = True
        if not matched:
            others.append(argument)
        index += 1
    source: Path = places.work_tree(config.repo)
    if config.source:
        source = source / config.source
    bin_dir: Path = places.seed / 'bin'
    command: list[str] = ['cmake', '--fresh', *initial, '-S', str(source),
                          '-B', str(places.build_tree(config.repo, config.name)), '-G', 'Ninja',
                          '-DCMAKE_C_COMPILER=' + str(bin_dir / 'clang'),
                          '-DCMAKE_CXX_COMPILER=' + str(bin_dir / 'clang++'),
                          '-DCMAKE_ASM_COMPILER=' + str(bin_dir / 'clang'),
                          '-DCMAKE_AR=' + str(places.wrappers / 'record-ar'),
                          '-DCMAKE_RANLIB=' + str(bin_dir / 'llvm-ranlib'),
                          '-DCMAKE_C_COMPILER_LAUNCHER=' + launcher(places, 'compile'),
                          '-DCMAKE_CXX_COMPILER_LAUNCHER=' + launcher(places, 'compile'),
                          '-DCMAKE_ASM_COMPILER_LAUNCHER=' + launcher(places, 'compile'),
                          '-DCMAKE_C_LINKER_LAUNCHER=' + launcher(places, 'link'),
                          '-DCMAKE_CXX_LINKER_LAUNCHER=' + launcher(places, 'link'),
                          '-DFETCHCONTENT_FULLY_DISCONNECTED=ON']
    for variable in FLAG_VARIABLES:
        value_words: list[str] = list(seeded[FLAG_VARIABLES[variable]])
        own: str | None = given.get(variable)
        if own:
            value_words.append(own)
        command.append('-D' + variable + '=' + ' '.join(value_words))
    command.extend(others)
    return command


def build_environment(places: common.Places, jobs: int, config: Config) -> dict[str, str]:
    """The whole environment of a configure or build, built here and handed to the process as
    its only environment: nothing of the caller's reaches it. PATH puts the seed's wrappers first
    (GUI.Forms' toolchain file finds clang and ld.lld on it); MIR_RECORD names the build for
    record.py. A Linux target also gets GUI_FORMS_LLVM_RUNTIME, the seed's runtime tree, which
    GUI.Forms' toolchain file requires, and pkg-config pointed at the seed's sysroot alone:
    PKG_CONFIG_LIBDIR its multiarch and shared .pc folders, PKG_CONFIG_SYSROOT_DIR the sysroot
    (prefixed to every path a .pc file gives) and PKG_CONFIG_PATH empty."""
    environment: dict[str, str] = {
        'PATH': str(places.seed / 'bin') + ':/usr/bin:/bin',
        'HOME': str(Path.home()),
        'LANG': 'C.UTF-8',
        'LC_ALL': 'C.UTF-8',
        'TMPDIR': str(places.scratch),
        'CMAKE_BUILD_PARALLEL_LEVEL': str(jobs),
        'MIR_JOBS': str(jobs),
        'MIR_SLOT': os.environ.get('MIR_SLOT', ''),
        'MIR_YARD': str(places.yard),
        'MIR_RECORD': config.repo + '/' + config.name,
    }
    linux: tuple[str, str] | None = LINUX_TREES.get(config.target)
    if linux is not None:
        tree: str = linux[0]
        triple: str = linux[1]
        sysroot: Path = places.seed / 'sysroots' / tree
        environment['GUI_FORMS_LLVM_RUNTIME'] = str(places.seed / 'runtimes' / tree)
        environment['PKG_CONFIG_SYSROOT_DIR'] = str(sysroot)
        environment['PKG_CONFIG_LIBDIR'] = (str(sysroot / 'usr' / 'lib' / triple / 'pkgconfig') + ':'
                                            + str(sysroot / 'usr' / 'share' / 'pkgconfig'))
        environment['PKG_CONFIG_PATH'] = ''
    places.scratch.mkdir(parents=True, exist_ok=True)
    return environment


def run_logged(command: list[str], log: Path, environment: dict[str, str], cwd: Path | None = None) -> int:
    """Runs command with standard output and error appended to log; returns its exit status."""
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open('ab') as stream:
        stream.write(b'$ ' + os.fsencode(shlex.join(command)) + b'\n')
        stream.flush()
        completed: subprocess.CompletedProcess[bytes] = subprocess.run(
            command, stdout=stream, stderr=subprocess.STDOUT, env=environment, cwd=cwd, check=False)
    return completed.returncode


# ---------------------------------------------------------------------------------------------
# Work trees

def git(arguments: list[str], cwd: Path | None = None) -> str:
    completed: subprocess.CompletedProcess[str] = subprocess.run(
        ['git', '-c', 'safe.directory=*', *arguments], cwd=cwd, capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        common.fail('git ' + ' '.join(arguments) + ' failed: ' + completed.stderr.strip())
    return completed.stdout


def check_out(places: common.Places, repo: str, commit: str) -> Path:
    """The work tree of repo at commit, detached and clean: cloned from the mirror with
    --no-local when absent, fetched from it when the commit is missing."""
    if commit == '-' or len(commit) != 40:
        common.fail('pins: repo ' + repo + ' has no 40-digit commit (the integrator fills the pins)')
    mirror: Path = places.mirrors / (repo + '.git')
    work: Path = places.work_tree(repo)
    if not work.is_dir():
        if not mirror.is_dir():
            common.fail('no mirror at ' + str(mirror))
        work.parent.mkdir(parents=True, exist_ok=True)
        # The mirrors belong to another user (safe.directory, set per command in git())
        # and borrow objects from rotating generations through alternates; a clone over
        # the pack protocol (--no-local, file://) copies every object it needs and
        # inherits no alternate.
        git(['clone', '--quiet', '--no-local', '--no-checkout', '-c', 'core.autocrlf=false',
             'file://' + str(mirror), str(work)])
    else:
        status: str = git(['-C', str(work), 'status', '--porcelain', '--untracked-files=all', '--ignored=no'])
        if status.strip():
            common.fail('the work tree ' + str(work) + ' is not clean; remove it to clone again')
    present: subprocess.CompletedProcess[str] = subprocess.run(
        ['git', '-c', 'safe.directory=*', '-C', str(work), 'cat-file', '-e', commit + '^{commit}'],
        capture_output=True, text=True, check=False)
    if present.returncode != 0:
        git(['-C', str(work), 'fetch', '--quiet', 'origin'])
    git(['-C', str(work), 'checkout', '--quiet', '--detach', commit])
    head: str = git(['-C', str(work), 'rev-parse', 'HEAD']).strip()
    if head != commit:
        common.fail(repo + ' is at ' + head + ' after checkout, not ' + commit)
    if (work / '.gitmodules').is_file():
        print('assemble: ' + repo + ' declares submodules, which the corpus does not fetch', flush=True)
    return work


def lockstep_commit(work: Path, lock_file: str, section: str) -> str:
    """The `commit = "<hex>"` of [section] in a repository's TOML-style lock file."""
    path: Path = work / lock_file
    if not path.is_file():
        common.fail('no ' + lock_file + ' in ' + str(work))
    current: str = ''
    line: str
    for line in path.read_text(encoding='utf-8').split('\n'):
        stripped: str = line.strip()
        if stripped.startswith('[') and stripped.endswith(']'):
            current = stripped[1:-1]
        elif current == section and stripped.startswith('commit = "') and stripped.endswith('"'):
            return stripped[len('commit = "'):-1]
    common.fail(str(path) + ' has no commit in [' + section + ']')


def store_tracked_files(places: common.Places, repo: str, commit: str, work: Path) -> None:
    """Stores every tracked file of the work tree by content and writes index/repo/<repo>.files
    and .repo. A symbolic link is followed when it stays inside the tree and refused otherwise; a
    submodule entry (a directory) holds no file of this tree and is reported."""
    listing: str = git(['-C', str(work), 'ls-files', '-z', '--cached'])
    lines: list[bytes] = []
    root: Path = work.resolve()
    relative: str
    for relative in listing.split('\0'):
        if not relative:
            continue
        path: Path = work / relative
        if path.is_dir() and not path.is_symlink():
            print('assemble: ' + repo + ': ' + relative + ' is a submodule entry; not stored', flush=True)
            continue
        if path.is_symlink():
            target: Path = path.resolve()  # a link to a directory is refused below as linking to no file
            if not target.is_relative_to(root) or not target.is_file():
                common.fail(repo + ': ' + relative + ' links outside the tree or to no file')
        stored: common.StoredFile = common.store_file(places, path)
        lines.append(common.file_record(stored, 'repo:' + repo, relative))
    common.write_records(places.index / 'repo' / (repo + '.files'), sorted(lines))
    common.write_records(places.index / 'repo' / (repo + '.repo'), [common.record_line(['repo', repo, commit])])


# ---------------------------------------------------------------------------------------------
# Wrappers

def write_wrapper(path: Path, text: str) -> None:
    common.write_atomically(path, text.encode('utf-8'))
    os.chmod(path, 0o755)


def write_wrappers(places: common.Places) -> None:
    """The scripts the builds name, in $MIR_YARD/corpus/work/bin/:
    record-compile, record-link  the compiler and linker launchers: record.py for that kind;
    record-ar  CMAKE_AR: the seed's llvm-ar through record.py (`archive`);
    clang-scan-deps  CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS: the seed's own launcher of it
               (mir/boot/SEED.md), so that the real binary never runs against the host's C++
               library."""
    record: Path = places.installed / 'record.py'
    if not record.is_file():
        common.fail('no installed launcher at ' + str(record) + ': run mir/boot/corpus/install.sh first')
    for kind in ('compile', 'link'):
        write_wrapper(places.wrappers / ('record-' + kind),
                      '#!/bin/sh\nexec ' + sys.executable + ' -I ' + str(record) + ' ' + kind + ' -- "$@"\n')
    write_wrapper(places.wrappers / 'record-ar',
                  '#!/bin/sh\nexec ' + sys.executable + ' -I ' + str(record) + ' archive -- '
                  + str(places.seed / 'bin' / 'llvm-ar') + ' "$@"\n')
    write_wrapper(places.wrappers / 'clang-scan-deps',
                  '#!/bin/sh\nexec ' + str(places.seed / 'bin' / 'clang-scan-deps') + ' "$@"\n')


# ---------------------------------------------------------------------------------------------
# Indexing a record file

class RecordedCommand:
    """One command record of a record file and the expansion its group carried."""

    def __init__(self, kind: str, status: int, cwd: str, argv: list[str]) -> None:
        self.kind: str = kind
        self.status: int = status
        self.cwd: str = cwd
        self.argv: list[str] = argv
        self.expanded: RecordedCommand | None = None


class RecordFile:
    """A record file's command records in file order and its `file` records."""

    def __init__(self) -> None:
        self.commands: list[RecordedCommand] = []
        self.generated: list[tuple[str, str, str]] = []


def read_record_file(path: Path) -> RecordFile:
    """The command records in file order, each link with the `link-expanded` record that follows
    it in its group, and every `file` record (digest, size, tokenized path)."""
    recorded: RecordFile = RecordFile()
    if not path.is_file():
        return recorded
    previous: RecordedCommand | None = None
    raw: bytes
    for raw in path.read_bytes().split(b'\n'):
        words: list[bytes] = common.parse_line(raw)
        if not words:
            continue
        kind: str = common.word_text(words[0])
        if kind == 'file' and len(words) == 4:
            recorded.generated.append((common.word_text(words[1]), common.word_text(words[2]),
                                       os.fsdecode(words[3])))
            continue
        if kind not in ('compile', 'archive', 'link', 'link-expanded') or len(words) < 4:
            common.fail(str(path) + ': unknown record ' + raw[:120].decode('utf-8', 'replace'))
        count: int = int(common.word_text(words[3]))
        argv: list[str] = []
        word: bytes
        for word in words[4 + count:]:
            argv.append(os.fsdecode(word))
        command: RecordedCommand = RecordedCommand(kind, int(common.word_text(words[1])), os.fsdecode(words[2]), argv)
        if kind == 'link-expanded':
            if previous is None or previous.kind != 'link':
                common.fail(str(path) + ': a link-expanded record follows no link')
            previous.expanded = command
            continue
        recorded.commands.append(command)
        previous = command
    return recorded


def is_probe(command: RecordedCommand) -> bool:
    """A configure-time probe (try_compile, check_*): run in CMake's scratch folders."""
    mark: str
    for mark in PROBE_MARKS:
        if mark in command.cwd:
            return True
        argument: str
        for argument in command.argv:
            if mark in argument:
                return True
    return False


def word_after(argv: list[str], flag: str) -> str:
    index: int = 0
    while index + 1 < len(argv):
        if argv[index] == flag:
            return argv[index + 1]
        index += 1
    return ''


def archive_output(argv: list[str]) -> str:
    """The archive an archiver command writes: its first argument naming an archive, or `-` for
    an MRI script (-M), which names its archive on standard input."""
    argument: str
    for argument in argv[1:]:
        if argument.endswith(ARCHIVE_SUFFIXES):
            return argument
    return '-'


def classify_source(places: common.Places, repo: str, config: str, path: str) -> tuple[str, bool]:
    """(path as the unit records it, whether the file was generated). A source outside the
    corpus is refused."""
    tokens: common.PathTokens = common.PathTokens(places, repo, config)
    tokenized: str = tokens.tokenize(os.path.normpath(path))
    if tokenized.startswith('@REPO@/'):
        return tokenized[len('@REPO@/'):], False
    if tokenized.startswith('@WORK@/'):
        return tokenized, False
    if tokenized.startswith('@BUILD@/') or tokenized.startswith('@CORPUS@/'):
        return tokenized, True
    common.fail(repo + ' ' + config + ': the unit source ' + path + ' lies outside the corpus')


def generated_path(places: common.Places, path: str) -> str:
    """A generated file's record path: its path relative to the corpus folder."""
    relative: str = os.path.relpath(os.path.normpath(path), str(places.corpus))
    return relative


def tokenized_command(tokens: common.PathTokens, command: RecordedCommand) -> common.StoredCommand:
    argv: list[str] = []
    argument: str
    for argument in command.argv:
        argv.append(tokens.tokenize(argument))
    stored: common.StoredCommand = common.StoredCommand(tokens.tokenize(command.cwd), argv)
    return stored


class IndexCounts:
    def __init__(self) -> None:
        self.units: int = 0
        self.archives: int = 0
        self.links: int = 0
        self.probes: int = 0
        self.failed: int = 0
        self.skipped: dict[str, int] = {}


def index_record_file(places: common.Places, config: Config) -> IndexCounts:
    """Writes the configuration's units index from its record file:
    `unit <id> <repo> <config> <path> <source sha256>` and `command <id> <sha256>` per C or C++
    compile, `archive <id> <repo> <config> <output> <sha256>` per archive command,
    `link <id> <repo> <config> <output> <sha256>` per link and `link-expanded <link-id> <sha256>`
    per expansion, the digests naming stored commands (corpus_common.command_file), and one
    `file` record per generated file. Configure probes are counted and left out; a failed
    command is indexed and counted."""
    recorded: RecordFile = read_record_file(places.record_file(config.repo, config.name))
    tokens: common.PathTokens = common.PathTokens(places, config.repo, config.name)
    counts: IndexCounts = IndexCounts()
    lines: list[bytes] = []
    seen: set[str] = set()
    command: RecordedCommand
    for command in recorded.commands:
        if is_probe(command):
            counts.probes += 1
            continue
        if command.status != 0:
            counts.failed += 1
        stored_command: common.StoredCommand = tokenized_command(tokens, command)
        identity: str
        vector: common.StoredFile
        if command.kind == 'compile':
            source: str = word_after(command.argv, '-c')
            if not source.endswith(UNIT_SUFFIXES):
                suffix: str = os.path.splitext(source)[1] if source else '(no-source)'
                counts.skipped[suffix] = counts.skipped.get(suffix, 0) + 1
                continue
            absolute: str = os.path.join(command.cwd, source)
            recorded_path: str
            generated: bool
            recorded_path, generated = classify_source(places, config.repo, config.name, absolute)
            stored_source: common.StoredFile = common.store_file(places, Path(absolute))
            if generated:
                lines.append(common.file_record(stored_source, 'generated', generated_path(places, absolute)))
            identity = common.command_identity([config.repo, config.name, recorded_path], stored_command)
            if identity in seen:
                continue
            seen.add(identity)
            vector = common.store_bytes(places, common.command_file(stored_command))
            lines.append(common.record_line(['unit', identity, config.repo, config.name, recorded_path,
                                             stored_source.digest]))
            lines.append(common.record_line(['command', identity, vector.digest]))
            counts.units += 1
            continue
        output: str
        if command.kind == 'archive':
            output = archive_output(command.argv)
        else:
            output = word_after(command.argv, '-o') or '-'
        if output != '-':
            output = tokens.tokenize(os.path.normpath(os.path.join(command.cwd, output)))
        identity = common.command_identity([command.kind, config.repo, config.name, output], stored_command)
        if identity in seen:
            continue
        seen.add(identity)
        vector = common.store_bytes(places, common.command_file(stored_command))
        lines.append(common.record_line([command.kind, identity, config.repo, config.name, output, vector.digest]))
        if command.kind == 'archive':
            counts.archives += 1
            continue
        counts.links += 1
        if command.expanded is not None and command.expanded.status == 0:
            expanded: common.StoredCommand = tokenized_command(tokens, command.expanded)
            expanded_vector: common.StoredFile = common.store_bytes(places, common.command_file(expanded))
            lines.append(common.record_line(['link-expanded', identity, expanded_vector.digest]))
    digest: str
    size: str
    path: str
    for digest, size, path in recorded.generated:
        lines.append(common.record_line(['file', digest, size, 'generated',
                                         generated_path(places, tokens.resolve(path))]))
    common.write_records(places.units_index(config.repo, config.name), sorted(set(lines)))
    return counts


# ---------------------------------------------------------------------------------------------
# Building one configuration

def missing_needs(places: common.Places, config: Config) -> list[str]:
    missing: list[str] = []
    need: str
    for need in config.needs:
        resolved: str = resolve_tokens(places, config.repo, config.name, need)
        if not Path(resolved).exists():
            missing.append(resolved)
    return missing


def run_provide_steps(places: common.Places, config: Config, jobs: int, log: Path) -> list[bytes]:
    """The configuration's provide steps, in order, on its finished build: `install` (cmake
    --install into the configuration's install prefix) and `test-cache` (GUI.Forms'
    tools/test_cache.py pack, unpacked into $MIR_YARD/corpus/provide/<repo>/<config>/). Returns one
    status record per step; the first failing step ends the sequence."""
    environment: dict[str, str] = build_environment(places, jobs, config)
    build: Path = places.build_tree(config.repo, config.name)
    target: Path = places.provide / config.repo / config.name
    records: list[bytes] = []
    step: str
    for step in config.provides:
        status: int
        if step == 'install':
            status = run_logged(['cmake', '--install', str(build)], log, environment)
        elif step == 'test-cache':
            packed: Path = target / 'packed'
            shutil.rmtree(packed, ignore_errors=True)
            packed.mkdir(parents=True)
            script: Path = places.work_tree(config.repo) / 'tools' / 'test_cache.py'
            status = run_logged([sys.executable, '-B', str(script), 'pack', '--build-dir', str(build), '--platform',
                                 'linux-x64', '--kind', 'normal', '--output', str(packed)], log, environment)
            if status == 0:
                unpack_test_cache(packed, target)
        else:
            common.fail('configs: unknown provide step ' + step)
        records.append(common.record_line(['provide', step, str(status)]))
        if status != 0:
            break
    return records


def unpack_test_cache(packed: Path, target: Path) -> None:
    archives: list[Path] = sorted(packed.glob('*.tar.gz'))
    if len(archives) != 1:
        common.fail('test_cache.py pack left ' + str(len(archives)) + ' archives in ' + str(packed))
    shutil.rmtree(target / 'gui_forms_test_cache', ignore_errors=True)
    with tarfile.open(archives[0], 'r:gz') as archive:
        archive.extractall(target, filter='data')


def build_config(places: common.Places, seed: common.SeedLock, config: Config, jobs: int) -> bool:
    """Builds one configuration in full from an empty build tree, runs its provide steps and
    indexes its record file. True when the configuration is complete: configured, built,
    provided and indexed."""
    status_path: Path = places.status_index(config.repo, config.name)
    log: Path = places.corpus / 'log' / (config.repo + '-' + config.name + '.log')
    missing: list[str] = missing_needs(places, config)
    if missing:
        common.write_records(status_path, [common.record_line(['target', config.target]),
                                           common.record_line(['waiting', *missing])])
        print('assemble: ' + config.repo + ' ' + config.name + ' waits for ' + ' '.join(missing), flush=True)
        return False
    build: Path = places.build_tree(config.repo, config.name)
    shutil.rmtree(build, ignore_errors=True)
    build.mkdir(parents=True)
    log.unlink(missing_ok=True)
    places.units_index(config.repo, config.name).unlink(missing_ok=True)
    environment: dict[str, str] = build_environment(places, jobs, config)
    started: float = time.monotonic()
    configured: int = run_logged(configure_command(places, seed, config), log, environment)
    built: int = -1
    if configured == 0:
        built = run_logged(['cmake', '--build', str(build), '--parallel', str(jobs), '--', '-k', '0'], log,
                           environment)
    seconds: float = time.monotonic() - started
    status_lines: list[bytes] = [
        common.record_line(['target', config.target]),
        common.record_line(['configure', str(configured), str(log)]),
        common.record_line(['build', str(built), '%.1f' % seconds]),
    ]
    provided: bool = True
    if built == 0 and config.provides:
        provide_lines: list[bytes] = run_provide_steps(places, config, jobs, log)
        status_lines.extend(provide_lines)
        provided = len(provide_lines) == len(config.provides) and provide_lines[-1].endswith(b' 0')
    counts: IndexCounts = index_record_file(places, config)
    status_lines.extend([
        common.record_line(['units', str(counts.units)]),
        common.record_line(['archives', str(counts.archives)]),
        common.record_line(['links', str(counts.links)]),
        common.record_line(['probes', str(counts.probes)]),
        common.record_line(['failed', str(counts.failed)]),
    ])
    suffix: str
    for suffix in sorted(counts.skipped):
        status_lines.append(common.record_line(['skipped', suffix, str(counts.skipped[suffix])]))
    common.write_records(status_path, status_lines)
    complete: bool = configured == 0 and built == 0 and provided
    print('assemble: ' + config.repo + ' ' + config.name + ': configure ' + str(configured) + ', build '
          + str(built) + ', ' + str(counts.units) + ' units, ' + str(counts.archives) + ' archives, '
          + str(counts.links) + ' links, ' + ('%.0f' % seconds) + ' s; see ' + str(log), flush=True)
    return complete


def command_sources(places: common.Places, argv: list[str]) -> int:
    common.under_slot(places, Path(__file__).resolve(), sys.argv[1:])
    jobs: int = common.slot_jobs()
    pins: Pins = read_pins(places)
    configs: list[Config] = read_configs(places)
    seed: common.SeedLock = common.read_seed_lock(places.seed_lock)
    chosen: list[str] = list(argv) if argv else list(pins.repos)
    name: str
    for name in chosen:
        if name not in pins.commits:
            common.fail('pins names no repo ' + name)
    # Every pinned tree first, so that a lockstep check and a configuration that reads a sibling
    # tree (FETCHCONTENT_SOURCE_DIR_*) find it at its pin.
    works: dict[str, Path] = {}
    for name in pins.repos:
        works[name] = check_out(places, name, pins.commits[name])
    repo: str
    lock_file: str
    section: str
    pinned: str
    for repo, lock_file, section, pinned in pins.lockstep:
        locked: str = lockstep_commit(works[repo], lock_file, section)
        if locked != pins.commits[pinned]:
            common.fail(repo + '/' + lock_file + ' [' + section + '] pins ' + locked + ', but pins has ' + pinned
                        + ' at ' + pins.commits[pinned] + ': pin the commit the lock names')
    for name in chosen:
        store_tracked_files(places, name, pins.commits[name], works[name])
    write_wrappers(places)
    complete: bool = True
    config: Config
    for name in chosen:
        for config in configs:
            if config.repo != name:
                continue
            if config.wait:
                common.write_records(places.status_index(config.repo, config.name),
                                     [common.record_line(['target', config.target]),
                                      common.record_line(['wait', config.wait])])
                print('assemble: ' + config.repo + ' ' + config.name + ' is not built: ' + config.wait, flush=True)
                continue
            finished: bool = build_config(places, seed, config, jobs)
            complete = complete and finished
    return 0 if complete else 1


def command_provide(places: common.Places, argv: list[str]) -> int:
    """Runs a built configuration's provide steps again."""
    if len(argv) != 2:
        common.fail('usage: assemble.py provide <repo> <config>')
    common.under_slot(places, Path(__file__).resolve(), sys.argv[1:])
    jobs: int = common.slot_jobs()
    chosen: Config | None = None
    config: Config
    for config in read_configs(places):
        if config.repo == argv[0] and config.name == argv[1]:
            chosen = config
    if chosen is None or not chosen.provides:
        common.fail('configs has no provide record for ' + argv[0] + ' ' + argv[1])
    if not (places.build_tree(chosen.repo, chosen.name) / 'build.ninja').is_file():
        common.fail(chosen.repo + ' ' + chosen.name + ' is not built: run assemble.py sources ' + chosen.repo)
    log: Path = places.corpus / 'log' / ('provide-' + chosen.repo + '-' + chosen.name + '.log')
    records: list[bytes] = run_provide_steps(places, chosen, jobs, log)
    line: bytes
    for line in records:
        print('assemble: ' + line.decode('utf-8'), flush=True)
    finished: bool = len(records) == len(chosen.provides) and records[-1].endswith(b' 0')
    return 0 if finished else 1


# ---------------------------------------------------------------------------------------------
# Headers from the oracle's depfiles

def header_origin(places: common.Places, path: str) -> tuple[str, str] | None:
    """(origin, record path) of a file a unit read, or None when it lies outside every corpus
    root (the host's own headers: a leak the seed's sysroot must prevent)."""
    seed: str = str(places.seed) + '/'
    roots: list[tuple[str, str]] = [
        (seed + 'runtimes/', 'libcxx'),
        (seed + 'sysroots/', 'sysroot'),
        (seed + 'llvm/lib/clang/', 'resource'),
    ]
    prefix: str
    origin: str
    for prefix, origin in roots:
        if path.startswith(prefix):
            return origin, path[len(seed):]
    work: str = str(places.work) + '/'
    if path.startswith(work):
        rest: str = path[len(work):]
        slash: int = rest.find('/')
        if slash > 0:
            return 'repo:' + rest[:slash], rest[slash + 1:]
    corpus: str = str(places.corpus) + '/'
    if path.startswith(corpus):
        return 'generated', path[len(corpus):]
    return None


def command_headers(places: common.Places, argv: list[str]) -> int:
    """Stores every file named by the depfile of an accepted pp-tokens answer of a corpus unit
    and writes index/headers.files. Any file outside the corpus roots refuses the whole index,
    listing the files, so that no host header enters the corpus unseen."""
    if argv:
        common.fail('usage: assemble.py headers')
    answers: Path = places.answers / 'pp-tokens'
    if not answers.is_dir():
        common.fail('no pp-tokens answers at ' + str(answers) + ': run oracle batch pp-tokens first')
    records: dict[bytes, bytes] = {}
    foreign: list[str] = []
    answer_path: Path
    for answer_path in sorted(answers.iterdir()):
        if answer_path.name.startswith('.'):
            continue
        fields: dict[bytes, list[bytes]] = {}
        record: list[bytes]
        for record in common.read_records(answer_path):
            fields[record[0]] = record[1:]
        if fields.get(b'result', [b''])[0] != b'accepted' or fields.get(b'unit', [b'-'])[0] == b'-':
            continue
        depfile: list[bytes] | None = fields.get(b'depfile')
        if depfile is None:
            common.fail('an accepted corpus answer has no depfile: ' + str(answer_path))
        repo: str = common.word_text(fields[b'repo'][0])
        config: str = common.word_text(fields[b'config'][0])
        tokens: common.PathTokens = common.PathTokens(places, repo, config)
        command: common.StoredCommand = common.read_command(places, common.word_text(fields[b'command'][0]))
        cwd: str = tokens.resolve(command.cwd)
        prerequisite: bytes
        for prerequisite in common.depfile_paths(common.load_stored(places, common.word_text(depfile[0]))):
            text: str = os.path.normpath(os.path.join(cwd, os.fsdecode(prerequisite)))
            placed: tuple[str, str] | None = header_origin(places, text)
            if placed is None:
                foreign.append(text)
                continue
            key: bytes = common.record_line([placed[0], placed[1]])
            if key in records:
                continue
            stored: common.StoredFile = common.store_file(places, Path(text))
            records[key] = common.file_record(stored, placed[0], placed[1])
    if foreign:
        unique: list[str] = sorted(set(foreign))
        common.fail(str(len(unique)) + ' files read by units lie outside the corpus roots, for example '
                    + ', '.join(unique[:20]))
    lines: list[bytes] = sorted(records.values())
    common.write_records(places.index / 'headers.files', lines)
    print('assemble: ' + str(len(lines)) + ' files read by preprocessing stored', flush=True)
    return 0


# ---------------------------------------------------------------------------------------------
# Archives: conformance suites and the judge files

def fetch_archive(places: common.Places, url: str, digest: str) -> Path:
    """The archive at url, downloaded once into corpus/archives/<sha256> and checked against
    digest; a mismatch keeps nothing."""
    if digest == '-' or len(digest) != 64:
        common.fail('the archive ' + url + ' has no pinned SHA-256 (the integrator fills it)')
    target: Path = places.corpus / 'archives' / digest
    if target.is_file():
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    partial: Path = target.with_name(digest + '.partial')
    hasher: 'hashlib._Hash' = hashlib.sha256()
    total: int = 0
    with urllib.request.urlopen(url, timeout=120) as response, partial.open('wb') as stream:
        while True:
            block: bytes = response.read(1 << 20)
            if not block:
                break
            total += len(block)
            if total > ARCHIVE_LIMIT:
                partial.unlink(missing_ok=True)
                common.fail('the archive ' + url + ' exceeds ' + str(ARCHIVE_LIMIT) + ' bytes')
            hasher.update(block)
            stream.write(block)
    if hasher.hexdigest() != digest:
        partial.unlink(missing_ok=True)
        common.fail('the archive ' + url + ' has SHA-256 ' + hasher.hexdigest() + ', not the pinned ' + digest)
    os.replace(partial, target)
    return target


def member_path(name: str) -> str:
    """A member's path below the archive's top folder; absolute or escaping names are refused."""
    parts: list[str] = name.split('/')
    if name.startswith('/') or '..' in parts:
        common.fail('an archive member escapes the archive: ' + name)
    return '/'.join(parts[1:])


def command_archive(places: common.Places, argv: list[str]) -> int:
    """Stores the members an `archive <kind> <name> <version> <licence> <url> <sha256>` record
    admits: for kind `conformance`, the regular files under the record's `select` prefixes and
    under none of its `exclude` prefixes; for kind `judge`, the twelve judge files. Writes
    index/archive/<name>.records."""
    if len(argv) != 1:
        common.fail('usage: assemble.py archive <name>')
    pins: Pins = read_pins(places)
    spec: list[str] | None = pins.archives.get(argv[0])
    if spec is None:
        common.fail('pins has no archive record named ' + argv[0])
    kind: str = spec[0]
    name: str = spec[1]
    version: str = spec[2]
    licence: str = spec[3]
    path: Path = fetch_archive(places, spec[4], spec[5])
    selections: list[str] = pins.selections.get(name, [])
    exclusions: list[str] = pins.exclusions.get(name, [])
    if kind == 'conformance' and not selections:
        common.fail('pins: the conformance archive ' + name + ' has no select record')
    if kind not in ('conformance', 'judge'):
        common.fail('pins: archive kind ' + kind + ' is neither conformance nor judge')
    wanted: dict[str, str] = {}
    tally_name: str
    archive_name: str
    for tally_name, archive_name in JUDGE_FILES:
        wanted[archive_name] = tally_name
    lines: list[bytes] = []
    found: set[str] = set()
    with tarfile.open(path, 'r:*') as archive:
        member: tarfile.TarInfo
        for member in archive:
            if not member.isfile():
                continue
            relative: str = member_path(member.name)
            admitted: bool = False
            if kind == 'judge':
                admitted = relative in wanted
            else:
                prefix: str
                for prefix in selections:
                    if relative.startswith(prefix):
                        admitted = True
                for prefix in exclusions:
                    if relative.startswith(prefix):
                        admitted = False
            if not admitted:
                continue
            if member.size > MEMBER_LIMIT:
                common.fail('the archive member ' + relative + ' exceeds ' + str(MEMBER_LIMIT) + ' bytes')
            stream = archive.extractfile(member)
            if stream is None:
                common.fail('the archive member ' + relative + ' cannot be read')
            stored: common.StoredFile = common.store_bytes(places, stream.read())
            if kind == 'judge':
                lines.append(common.file_record(stored, 'judge', relative))
                lines.append(common.record_line(['judge', wanted[relative], stored.digest]))
                found.add(relative)
            else:
                lines.append(common.file_record(stored, 'conformance', name + '/' + relative))
    if kind == 'judge' and len(found) != len(JUDGE_FILES):
        missing: list[str] = []
        for archive_name in wanted:
            if archive_name not in found:
                missing.append(archive_name)
        common.fail('the judge archive lacks ' + ', '.join(missing))
    if kind == 'conformance':
        lines.append(common.record_line(['conformance', name, version, licence]))
    common.write_records(places.index / 'archive' / (name + '.records'), sorted(lines))
    print('assemble: archive ' + name + ': ' + str(len(lines)) + ' records', flush=True)
    return 0


# ---------------------------------------------------------------------------------------------
# MIR's own sources

def command_mir(places: common.Places, argv: list[str]) -> int:
    """Stores every file under $MIR_YARD/<program>/src/mir/ for every mirrored program and writes
    index/mir.records with `mir <program>/src/mir/<path> <sha256>`."""
    if argv:
        common.fail('usage: assemble.py mir')
    lines: list[bytes] = []
    program: Path
    for program in sorted(places.yard.iterdir()):
        source: Path = program / 'src' / 'mir'
        if not source.is_dir():
            continue
        top: str
        directories: list[str]
        files: list[str]
        for top, directories, files in os.walk(source):
            directories.sort()
            if '.git' in directories:
                directories.remove('.git')
            name: str
            for name in sorted(files):
                path: Path = Path(top) / name
                if path.is_symlink() or not path.is_file():
                    continue
                stored: common.StoredFile = common.store_file(places, path)
                relative: str = os.path.relpath(str(path), str(places.yard))
                lines.append(common.record_line(['mir', relative, stored.digest]))
    common.write_records(places.index / 'mir.records', sorted(lines))
    print('assemble: ' + str(len(lines)) + ' MIR source files stored', flush=True)
    return 0


COMMANDS: dict[str, object] = {
    'sources': command_sources, 'provide': command_provide, 'headers': command_headers,
    'archive': command_archive, 'mir': command_mir,
}


def main(argv: list[str]) -> int:
    seed_lock: str = ''
    if len(argv) >= 2 and argv[0] == '--seed-lock':
        seed_lock = argv[1]
        argv = argv[2:]
    if not argv or argv[0] not in COMMANDS:
        print(__doc__, file=sys.stderr)
        return 2
    places: common.Places = common.default_places(seed_lock)
    command = COMMANDS[argv[0]]
    status: int = command(places, argv[1:])  # type: ignore[operator]
    return status


if __name__ == '__main__':
    common.run_main(main)
