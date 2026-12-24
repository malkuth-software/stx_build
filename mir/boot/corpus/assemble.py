"""assemble.py: gather the corpus's pinned inputs into the store and the index.

Runs on the build host only (`python3 -I assemble.py <command> ...`); mir/boot/CORPUS.md gives the
order of the commands and every format named here.

  sources [repo...]      clone each pinned repository from its mirror, store every tracked file,
                         configure each of its configurations (configs) with the seed, build the
                         generated sources the configuration's units can include, and index every
                         unit of its compilation database with its exact command
  provide <repo> <config>  build what a consumer configuration needs from a provider (configs
                         `provide` records): the one place a configuration is built in full
  headers                after `oracle.py pp`: store every file a unit's preprocessing read, from
                         the depfiles the oracle wrote
  archive <name>         fetch the archive a pins `archive` record names, check its digest, and
                         store the members it admits (conformance suites, the judge files)
  mir                    store MIR's own sources as mirrored under $MIR_YARD/<program>/src/mir/

Every command writes only under $MIR_YARD/corpus/ and reads the mirrors, the seed and the mirrored
harness. `sources` and `provide` compile (configure probes, generators and their host tools, the
provider's build), so they re-execute themselves under the yard's `slot`.

Failure: a refused input (an unfilled pin, a pin that disagrees with a lockstep lock, a dirty work
tree, a path outside the corpus) stops the command with a named failure before it writes the
affected index file; a configuration whose configure fails is recorded in its status file with the
log's path, and the command goes on to the next configuration and exits 1 at the end.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tarfile
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

SEED_TARGET: str = 'x86_64-linux'
NINJA_CHUNK: int = 400
# The outputs of custom commands that a compile can read: headers, textual includes and sources.
# A custom command's other outputs (stamps, documents, archives, test inputs) are not built.
GENERATED_SUFFIXES: tuple[str, ...] = ('.h', '.hh', '.hpp', '.hxx', '.inc', '.ipp', '.def', '.tcc', '.c', '.cc',
                                       '.cpp', '.cxx', '.cppm', '.ixx', '.mm', '.m', '.s', '.S')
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
    about it (`needs` paths that must exist first, `provide` steps it serves)."""

    def __init__(self, repo: str, name: str, arguments: list[str], line: bytes) -> None:
        self.repo: str = repo
        self.name: str = name
        self.arguments: list[str] = arguments
        self.line: bytes = line
        self.needs: list[str] = []
        self.provides: list[str] = []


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
        elif words[0] in ('needs', 'provide') and len(words) >= 4:
            owner: Config | None = by_key.get((words[1], words[2]))
            if owner is None:
                common.fail('configs: ' + words[0] + ' names ' + words[1] + ' ' + words[2] + ' before its config')
            if words[0] == 'needs':
                owner.needs.extend(words[3:])
            else:
                owner.provides.extend(words[3:])
        else:
            common.fail('configs: unknown record ' + ' '.join(words))
    return configs


def resolve_tokens(places: common.Places, repo: str, config: str, text: str) -> str:
    """The configs file's tokens: @SEED@, @BUILD@, @REPO@, @WORK@, @CORPUS@."""
    text = text.replace('@SEED@', str(places.seed))
    tokens: common.PathTokens = common.PathTokens(places, repo, config)
    resolved: str = tokens.resolve(text)
    return resolved


# ---------------------------------------------------------------------------------------------
# The seed's words, split between compiles and links

LINK_ONLY_PREFIXES: tuple[str, ...] = ('-fuse-ld=', '--ld-path=', '--rtlib=', '-rtlib=', '--unwindlib=', '-unwindlib=',
                                       '-Wl,', '-L', '-l', '-nostdlib', '-static', '-B', '-nodefaultlibs')
LINK_ONLY_WORDS: tuple[str, ...] = ('-pie', '-no-pie', '-shared', '-rdynamic')
BOTH_PREFIXES: tuple[str, ...] = ('--target=', '--sysroot=', '-resource-dir=', '--gcc-toolchain=', '-stdlib=')
COMPILE_PREFIXES: tuple[str, ...] = ('-isystem', '-I', '-idirafter', '-D', '-U', '-W', '-f', '-m', '-nostdinc', '-std=',
                                     '-g', '-O')
PAIRED_WORDS: dict[str, str] = {'-isystem': 'compile', '-idirafter': 'compile', '-I': 'compile', '-L': 'link',
                                '-Xlinker': 'link', '-target': 'both', '--sysroot': 'both', '-resource-dir': 'both'}


class SplitWords:
    def __init__(self) -> None:
        self.compile: list[str] = []
        self.link: list[str] = []


def word_class(word: str) -> str:
    """'compile', 'link' or 'both' for one seed word; any other word is refused by name, so that
    a new record in seed.lock is placed deliberately rather than guessed."""
    if word in LINK_ONLY_WORDS:
        return 'link'
    prefix: str
    for prefix in BOTH_PREFIXES:
        if word.startswith(prefix):
            return 'both'
    for prefix in LINK_ONLY_PREFIXES:
        if word.startswith(prefix):
            return 'link'
    for prefix in COMPILE_PREFIXES:
        if word.startswith(prefix):
            return 'compile'
    common.fail('seed.lock prefix word ' + repr(word) + ' is neither a compile nor a link word '
                '(assemble.py word_class)')


def split_seed_words(words: list[str]) -> SplitWords:
    """Compile words go to CMAKE_<LANG>_FLAGS, link words to the linker flags, so that no compile
    sees a link-only word (clang warns of it, and -Werror trees fail)."""
    split: SplitWords = SplitWords()
    index: int = 0
    while index < len(words):
        word: str = words[index]
        group: list[str] = [word]
        kind: str
        paired: str | None = PAIRED_WORDS.get(word)
        if paired is not None:
            if index + 1 >= len(words):
                common.fail('seed.lock prefix word ' + word + ' lacks its argument')
            group.append(words[index + 1])
            kind = paired
            index += 2
        else:
            kind = word_class(word)
            index += 1
        if kind in ('compile', 'both'):
            split.compile.extend(group)
        if kind in ('link', 'both'):
            split.link.extend(group)
    return split


FLAG_VARIABLES: dict[str, str] = {
    'CMAKE_C_FLAGS': 'c', 'CMAKE_ASM_FLAGS': 'c', 'CMAKE_CXX_FLAGS': 'cxx',
    'CMAKE_EXE_LINKER_FLAGS': 'link', 'CMAKE_SHARED_LINKER_FLAGS': 'link', 'CMAKE_MODULE_LINKER_FLAGS': 'link',
}


def configure_command(places: common.Places, seed: common.SeedLock, config: Config) -> list[str]:
    """The cmake command for one configuration: the seed as every compiler, its words for
    x86_64-linux (and the C++ runtime's words for C++ compiles and every link) placed first in the
    flag variables, ahead of the configuration's own value of the same variable, then the
    configuration's other arguments, initial-cache scripts (-C) first."""
    words: list[str] | None = seed.prefixes.get(SEED_TARGET)
    cxx_words: list[str] | None = seed.cxx_prefixes.get(SEED_TARGET)
    if words is None or cxx_words is None:
        common.fail('seed.lock has no prefix and prefix-cxx records for ' + SEED_TARGET)
    base: SplitWords = split_seed_words(words)
    cxx: SplitWords = split_seed_words(cxx_words)
    seeded: dict[str, list[str]] = {'c': base.compile, 'cxx': base.compile + cxx.compile, 'link': base.link + cxx.link}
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
        for variable in FLAG_VARIABLES:
            for spelling in ('-D' + variable + '=', '-D' + variable + ':STRING='):
                if argument.startswith(spelling):
                    given[variable] = argument[len(spelling):]
                    matched = True
        if not matched:
            others.append(argument)
        index += 1
    bin_dir: Path = places.seed / 'bin'
    command: list[str] = ['cmake', '--fresh', *initial, '-S', str(places.work_tree(config.repo)),
                          '-B', str(places.build_tree(config.repo, config.name)), '-G', 'Ninja',
                          '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
                          '-DCMAKE_C_COMPILER=' + str(bin_dir / 'clang'),
                          '-DCMAKE_CXX_COMPILER=' + str(bin_dir / 'clang++'),
                          '-DCMAKE_ASM_COMPILER=' + str(bin_dir / 'clang'),
                          '-DCMAKE_AR=' + str(bin_dir / 'llvm-ar'),
                          '-DCMAKE_RANLIB=' + str(bin_dir / 'llvm-ranlib'),
                          '-DFETCHCONTENT_FULLY_DISCONNECTED=ON']
    for variable in FLAG_VARIABLES:
        value_words: list[str] = list(seeded[FLAG_VARIABLES[variable]])
        own: str | None = given.get(variable)
        if own:
            value_words.append(own)
        command.append('-D' + variable + '=' + ' '.join(value_words))
    command.extend(others)
    return command


def build_environment(places: common.Places, jobs: int) -> dict[str, str]:
    """The whole environment of a configure or build: nothing else is inherited. PATH puts the
    seed's wrappers first (GUI.Forms' toolchain file finds clang and ld.lld on it), and
    GUI_FORMS_LLVM_RUNTIME names the seed's x86-64 runtime, which that toolchain file requires."""
    environment: dict[str, str] = {
        'PATH': str(places.seed / 'bin') + ':/usr/bin:/bin',
        'HOME': str(Path.home()),
        'LANG': 'C.UTF-8',
        'LC_ALL': 'C.UTF-8',
        'TMPDIR': str(places.corpus / 'tmp'),
        'GUI_FORMS_LLVM_RUNTIME': str(places.seed / 'runtimes' / 'linux-x64'),
        'CMAKE_BUILD_PARALLEL_LEVEL': str(jobs),
        'MIR_JOBS': str(jobs),
        'MIR_SLOT': os.environ.get('MIR_SLOT', ''),
    }
    (places.corpus / 'tmp').mkdir(parents=True, exist_ok=True)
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
        ['git', *arguments], cwd=cwd, capture_output=True, text=True, check=False)
    if completed.returncode != 0:
        common.fail('git ' + ' '.join(arguments) + ' failed: ' + completed.stderr.strip())
    return completed.stdout


def check_out(places: common.Places, repo: str, commit: str) -> Path:
    """The work tree of repo at commit, detached and clean: cloned from the mirror with
    --no-hardlinks when absent, fetched from it when the commit is missing."""
    if commit == '-' or len(commit) != 40:
        common.fail('pins: repo ' + repo + ' has no 40-digit commit (the integrator fills the pins)')
    mirror: Path = places.mirrors / (repo + '.git')
    work: Path = places.work_tree(repo)
    if not work.is_dir():
        if not mirror.is_dir():
            common.fail('no mirror at ' + str(mirror))
        work.parent.mkdir(parents=True, exist_ok=True)
        git(['clone', '--quiet', '--no-hardlinks', '--no-checkout', '-c', 'core.autocrlf=false', str(mirror), str(work)])
    else:
        status: str = git(['-C', str(work), 'status', '--porcelain', '--untracked-files=all', '--ignored=no'])
        if status.strip():
            common.fail('the work tree ' + str(work) + ' is not clean; remove it to clone again')
    present: subprocess.CompletedProcess[str] = subprocess.run(
        ['git', '-C', str(work), 'cat-file', '-e', commit + '^{commit}'], capture_output=True, text=True, check=False)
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
# Configure, generate, index

def generated_outputs(build: Path, environment: dict[str, str]) -> list[str]:
    """Every custom-command output of the Ninja graph whose name a compile can read."""
    completed: subprocess.CompletedProcess[str] = subprocess.run(
        ['ninja', '-C', str(build), '-t', 'targets', 'all'], capture_output=True, text=True, env=environment,
        check=False)
    if completed.returncode != 0:
        common.fail('ninja -t targets failed in ' + str(build) + ': ' + completed.stderr.strip())
    outputs: list[str] = []
    line: str
    for line in completed.stdout.split('\n'):
        separator: int = line.rfind(': ')
        if separator < 0:
            continue
        output: str = line[:separator]
        rule: str = line[separator + 2:].strip()
        if rule == 'CUSTOM_COMMAND' and output.endswith(GENERATED_SUFFIXES):
            outputs.append(output)
    return outputs


def classify_source(places: common.Places, repo: str, config: str, path: Path) -> tuple[str, str]:
    """(path as the unit records it, origin of the file record or '' when its repository's
    tracked files hold it). A source outside the corpus is refused."""
    text: str = os.path.normpath(str(path))
    tokens: common.PathTokens = common.PathTokens(places, repo, config)
    tokenized: str = tokens.tokenize(text)
    if tokenized.startswith('@REPO@/'):
        return tokenized[len('@REPO@/'):], ''
    if tokenized.startswith('@WORK@/'):
        return tokenized, ''
    if tokenized.startswith('@BUILD@/') or tokenized.startswith('@CORPUS@/'):
        return tokenized, 'generated'
    common.fail(repo + ' ' + config + ': the unit source ' + text + ' lies outside the corpus')


def index_units(places: common.Places, config: Config) -> int:
    """Reads compile_commands.json of the configuration and writes its units index: one `unit`
    and one `command` record per entry, every absolute corpus path tokenized. Every entry's
    directory must be the configure tree, which is where the oracle runs every unit."""
    build: Path = places.build_tree(config.repo, config.name)
    database_path: Path = build / 'compile_commands.json'
    if not database_path.is_file():
        common.fail('no compile_commands.json in ' + str(build))
    entries: list[dict[str, object]] = json.loads(database_path.read_text(encoding='utf-8'))
    tokens: common.PathTokens = common.PathTokens(places, config.repo, config.name)
    lines: list[bytes] = []
    seen: set[str] = set()
    entry: dict[str, object]
    for entry in entries:
        directory: str = os.path.normpath(str(entry['directory']))
        if directory != str(build):
            common.fail(config.repo + ' ' + config.name + ': an entry runs in ' + directory + ', not ' + str(build))
        argv: list[str]
        if 'arguments' in entry:
            argv = list(typing_list(entry['arguments']))
        else:
            argv = shlex.split(str(entry['command']))
        source: Path = Path(str(entry['file']))
        if not source.is_absolute():
            source = build / source
        recorded: str
        origin: str
        recorded, origin = classify_source(places, config.repo, config.name, source)
        stored: common.StoredFile = common.store_file(places, source)
        if origin:
            lines.append(common.file_record(stored, origin, generated_path(places, source)))
        tokenized: list[str] = []
        argument: str
        for argument in argv:
            tokenized.append(tokens.tokenize(argument))
        identity: str = common.unit_identity(config.repo, config.name, recorded, tokenized)
        if identity in seen:
            continue
        seen.add(identity)
        lines.append(common.record_line(['unit', identity, config.repo, config.name, recorded, stored.digest]))
        command_words: list[str | bytes] = ['command', identity]
        command_words.extend(tokenized)
        lines.append(common.record_line(command_words))
    common.write_records(places.units_index(config.repo, config.name), lines)
    return len(seen)


def typing_list(value: object) -> list[str]:
    if not isinstance(value, list):
        common.fail('a compile_commands.json entry has arguments that are not a list')
    out: list[str] = []
    item: object
    for item in value:
        out.append(str(item))
    return out


def generated_path(places: common.Places, path: Path) -> str:
    """A generated file's record path: its path relative to the corpus folder."""
    relative: str = os.path.relpath(os.path.normpath(str(path)), str(places.corpus))
    return relative


def missing_needs(places: common.Places, config: Config) -> list[str]:
    missing: list[str] = []
    need: str
    for need in config.needs:
        resolved: str = resolve_tokens(places, config.repo, config.name, need)
        if not Path(resolved).exists():
            missing.append(resolved)
    return missing


def assemble_config(places: common.Places, seed: common.SeedLock, config: Config, jobs: int) -> bool:
    """Configure, generate and index one configuration; True when its units index was written.
    The status file records each step's exit status (or what the configuration waits for)."""
    status_path: Path = places.status_index(config.repo, config.name)
    log: Path = places.corpus / 'log' / (config.repo + '-' + config.name + '.log')
    missing: list[str] = missing_needs(places, config)
    if missing:
        common.write_records(status_path, [common.record_line(['waiting', *missing])])
        print('assemble: ' + config.repo + ' ' + config.name + ' waits for ' + ' '.join(missing), flush=True)
        return False
    log.unlink(missing_ok=True)
    places.units_index(config.repo, config.name).unlink(missing_ok=True)
    environment: dict[str, str] = build_environment(places, jobs)
    command: list[str] = configure_command(places, seed, config)
    configured: int = run_logged(command, log, environment)
    if configured != 0:
        common.write_records(status_path, [common.record_line(['configure', str(configured), str(log)])])
        print('assemble: ' + config.repo + ' ' + config.name + ' failed to configure; see ' + str(log), flush=True)
        return False
    build: Path = places.build_tree(config.repo, config.name)
    outputs: list[str] = generated_outputs(build, environment)
    generated: int = 0
    start: int = 0
    while start < len(outputs):
        chunk: list[str] = outputs[start:start + NINJA_CHUNK]
        status: int = run_logged(['ninja', '-C', str(build), '-k', '0', '-j', str(jobs), *chunk], log, environment)
        if status != 0:
            generated = status
        start += NINJA_CHUNK
    count: int = index_units(places, config)
    common.write_records(status_path, [
        common.record_line(['configure', '0', str(log)]),
        common.record_line(['generate', str(generated), str(len(outputs))]),
        common.record_line(['units', str(count)]),
    ])
    if generated != 0:
        print('assemble: ' + config.repo + ' ' + config.name + ': some generated sources failed to build (status '
              + str(generated) + '); units that include them fail in the oracle. See ' + str(log), flush=True)
    print('assemble: ' + config.repo + ' ' + config.name + ': ' + str(count) + ' units', flush=True)
    return True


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
    complete: bool = True
    config: Config
    for name in chosen:
        for config in configs:
            if config.repo == name:
                written: bool = assemble_config(places, seed, config, jobs)
                complete = complete and written
    return 0 if complete else 1


# ---------------------------------------------------------------------------------------------
# Providers

def command_provide(places: common.Places, argv: list[str]) -> int:
    """Builds the provider configuration in full and runs its `provide` steps:
    `install` (cmake --build, then cmake --install into the configuration's install prefix) and
    `test-cache` (GUI.Forms' tools/test_cache.py pack, unpacked into
    $MIR_YARD/corpus/provide/<repo>/<config>/)."""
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
    build: Path = places.build_tree(chosen.repo, chosen.name)
    if not (build / 'build.ninja').is_file():
        common.fail(str(build) + ' is not configured: run assemble.py sources ' + chosen.repo + ' first')
    environment: dict[str, str] = build_environment(places, jobs)
    log: Path = places.corpus / 'log' / ('provide-' + chosen.repo + '-' + chosen.name + '.log')
    target: Path = places.provide / chosen.repo / chosen.name
    step: str
    for step in chosen.provides:
        status: int
        if step == 'install':
            status = run_logged(['cmake', '--build', str(build), '--parallel', str(jobs)], log, environment)
            if status == 0:
                status = run_logged(['cmake', '--install', str(build)], log, environment)
        elif step == 'test-cache':
            packed: Path = target / 'packed'
            shutil.rmtree(packed, ignore_errors=True)
            packed.mkdir(parents=True)
            script: Path = places.work_tree(chosen.repo) / 'tools' / 'test_cache.py'
            status = run_logged([sys.executable, '-B', str(script), 'pack', '--build-dir', str(build), '--platform',
                                 'linux-x64', '--kind', 'normal', '--output', str(packed)], log, environment)
            if status == 0:
                unpack_test_cache(packed, target)
        else:
            common.fail('configs: unknown provide step ' + step)
        if status != 0:
            common.fail('provide ' + chosen.repo + ' ' + chosen.name + ' step ' + step + ' failed (' + str(status)
                        + '); see ' + str(log))
    print('assemble: provided ' + chosen.repo + ' ' + chosen.name + ' into ' + str(target), flush=True)
    return 0


def unpack_test_cache(packed: Path, target: Path) -> None:
    archives: list[Path] = sorted(packed.glob('*.tar.gz'))
    if len(archives) != 1:
        common.fail('test_cache.py pack left ' + str(len(archives)) + ' archives in ' + str(packed))
    shutil.rmtree(target / 'gui_forms_test_cache', ignore_errors=True)
    with tarfile.open(archives[0], 'r:gz') as archive:
        archive.extractall(target, filter='data')


# ---------------------------------------------------------------------------------------------
# Headers from the oracle's depfiles

def depfile_paths(data: bytes) -> list[bytes]:
    """The prerequisites of the one rule in a Make-format depfile as clang writes it: lines
    continued by backslash-newline, a space in a name written `\\ `, `#` as `\\#`, `$` as `$$`."""
    words: list[bytes] = []
    current: bytearray = bytearray()
    index: int = 0
    while index < len(data):
        byte: int = data[index]
        following: int = data[index + 1] if index + 1 < len(data) else -1
        if byte == 0x5C and following in (0x0A, 0x0D):
            index += 2
            if following == 0x0D and index < len(data) and data[index] == 0x0A:
                index += 1
            if current:
                words.append(bytes(current))
                current = bytearray()
            continue
        if byte == 0x5C and following in (0x20, 0x23, 0x5C):
            current.append(following)
            index += 2
            continue
        if byte == 0x24 and following == 0x24:
            current.append(0x24)
            index += 2
            continue
        if byte in (0x20, 0x09, 0x0A, 0x0D):
            if current:
                words.append(bytes(current))
                current = bytearray()
            index += 1
            continue
        current.append(byte)
        index += 1
    if current:
        words.append(bytes(current))
    prerequisites: list[bytes] = []
    after_target: bool = False
    word: bytes
    for word in words:
        if not after_target:
            if word.endswith(b':'):
                after_target = True
            elif word == b':':
                after_target = True
            continue
        prerequisites.append(word)
    return prerequisites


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
    """Stores every file named by an accepted preprocessing answer's depfile and writes
    index/headers.files. Any file outside the corpus roots refuses the whole index, listing the
    files, so that no host header enters the corpus unseen."""
    if argv:
        common.fail('usage: assemble.py headers')
    answers: Path = places.answers / 'pp'
    if not answers.is_dir():
        common.fail('no preprocessing answers at ' + str(answers) + ': run oracle.py pp first')
    records: dict[bytes, bytes] = {}
    foreign: list[str] = []
    meta_path: Path
    for meta_path in sorted(answers.glob('*.meta')):
        fields: dict[bytes, list[bytes]] = {}
        record: list[bytes]
        for record in common.read_records(meta_path):
            fields[record[0]] = record[1:]
        if fields.get(b'result', [b''])[0] != b'accepted':
            continue
        repo: str = common.word_text(fields[b'repo'][0])
        config: str = common.word_text(fields[b'config'][0])
        build: Path = places.build_tree(repo, config)
        depfile: Path = meta_path.with_suffix('.d')
        if not depfile.is_file():
            common.fail('an accepted answer has no depfile: ' + str(depfile))
        prerequisite: bytes
        for prerequisite in depfile_paths(depfile.read_bytes()):
            text: str = os.fsdecode(prerequisite)
            if not os.path.isabs(text):
                text = os.path.join(str(build), text)
            text = os.path.normpath(text)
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
    under none of its `exclude` prefixes; for
    kind `judge`, the twelve judge files. Writes index/archive/<name>.records."""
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
