"""The shared vocabulary of the corpus harness: places, line records, digests, the store, the
seed's command words, stored commands and depfiles.

Runs on the build host only, under `python3 -I`, with the standard library alone (and the host's
/usr/bin/zstd). assemble.py, record.py, oracle.py and lock.py import this file from their own
directory, the one entry -I leaves out of sys.path, which each of them puts back explicitly and
alone; install.sh copies the four files together into $MIR_YARD/bin/corpus/.

Places (all under the yard, $MIR_YARD, default ~/mir):
  seed/                        the pinned seed (mir/boot/SEED.md) with its seed.lock; read only
  bin/corpus/                  the installed copy of this harness (install.sh)
  corpus/work/<repo>/          a clone of the repository at its pin, checked out detached
  corpus/work/bin/             the wrappers assemble.py writes (record-ar, clang-scan-deps)
  corpus/build/<repo>/<config>/      the full build of one configuration, with its record file
  corpus/provide/<repo>/<config>/    what a consumer configuration needs from a provider
  corpus/store/<aa>/<sha256>.zst     every stored file, zstd-compressed, named by the SHA-256 of
                               its uncompressed bytes (aa: the digest's first two hex digits)
  corpus/index/                the records assemble.py has established, which lock.py joins
  corpus/answers/<kind>/<key>  the oracle's answer records (mir/boot/CORPUS.md)

Line records: UTF-8 text, one record per line, words separated by single spaces. A word is
escaped so that it holds no space, tab, newline or carriage return: backslash is written `\\\\`,
space `\\s`, tab `\\t`, newline `\\n`, carriage return `\\r`, and the empty word `\\e`. A word that
is not UTF-8 is refused (a named failure), since every record file is UTF-8.
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import typing


class CorpusFailure(Exception):
    """A named failure at the harness's boundary: printed with its message, exit status 2."""


def fail(message: str) -> typing.NoReturn:
    raise CorpusFailure(message)


def run_main(main: typing.Callable[[list[str]], int]) -> None:
    """Runs main(argv), turning a CorpusFailure into its message on standard error and status 2."""
    status: int = 2
    try:
        status = main(sys.argv[1:])
    except CorpusFailure as failure:
        print('corpus: ' + str(failure), file=sys.stderr, flush=True)
        status = 2
    raise SystemExit(status)


# ---------------------------------------------------------------------------------------------
# Places

class Places:
    """Every path of the yard the harness reads or writes, fixed once at start."""

    def __init__(self, yard: Path, seed_lock: Path) -> None:
        self.yard: Path = yard
        self.seed: Path = yard / 'seed'
        self.slot: Path = yard / 'bin' / 'slot'
        self.run_on: Path = yard / 'bin' / 'run-on'
        self.installed: Path = yard / 'bin' / 'corpus'
        self.corpus: Path = yard / 'corpus'
        self.work: Path = self.corpus / 'work'
        self.wrappers: Path = self.work / 'bin'
        self.builds: Path = self.corpus / 'build'
        self.provide: Path = self.corpus / 'provide'
        self.store: Path = self.corpus / 'store'
        self.index: Path = self.corpus / 'index'
        self.answers: Path = self.corpus / 'answers'
        self.scratch: Path = self.corpus / 'tmp'
        self.harness: Path = Path(__file__).resolve().parent
        self.pins: Path = self.harness / 'pins'
        self.configs: Path = self.harness / 'configs'
        self.seed_lock: Path = seed_lock
        self.mirrors: Path = Path('/srv/gf-mirror/current')

    def work_tree(self, repo: str) -> Path:
        return self.work / repo

    def build_tree(self, repo: str, config: str) -> Path:
        return self.builds / repo / config

    def record_file(self, repo: str, config: str) -> Path:
        return self.build_tree(repo, config) / 'record'

    def units_index(self, repo: str, config: str) -> Path:
        return self.index / 'units' / repo / (config + '.units')

    def status_index(self, repo: str, config: str) -> Path:
        return self.index / 'units' / repo / (config + '.status')


def default_places(seed_lock_argument: str) -> Places:
    """The yard from $MIR_YARD (default ~/mir); seed.lock is the installed seed's own
    ($MIR_YARD/seed/seed.lock, which mir/boot/seed.lock commits) unless named."""
    yard_text: str = os.environ.get('MIR_YARD', '')
    yard: Path = Path(yard_text) if yard_text else Path.home() / 'mir'
    yard = yard.resolve()
    seed_lock: Path = yard / 'seed' / 'seed.lock'
    if seed_lock_argument:
        seed_lock = Path(seed_lock_argument)
    places: Places = Places(yard, seed_lock)
    return places


# ---------------------------------------------------------------------------------------------
# Line records

ESCAPES: dict[int, bytes] = {0x5C: b'\\\\', 0x20: b'\\s', 0x09: b'\\t', 0x0A: b'\\n', 0x0D: b'\\r'}
UNESCAPES: dict[int, int] = {0x5C: 0x5C, 0x73: 0x20, 0x74: 0x09, 0x6E: 0x0A, 0x72: 0x0D}


def escape_word(word: bytes) -> bytes:
    if not word:
        return b'\\e'
    out: bytearray = bytearray()
    byte: int
    for byte in word:
        replacement: bytes | None = ESCAPES.get(byte)
        if replacement is None:
            out.append(byte)
        else:
            out.extend(replacement)
    return bytes(out)


def unescape_word(word: bytes) -> bytes:
    if word == b'\\e':
        return b''
    out: bytearray = bytearray()
    index: int = 0
    while index < len(word):
        byte: int = word[index]
        if byte != 0x5C:
            out.append(byte)
            index += 1
            continue
        if index + 1 >= len(word):
            fail('a record word ends in a lone backslash: ' + repr(word))
        replacement: int | None = UNESCAPES.get(word[index + 1])
        if replacement is None:
            fail('a record word holds an unknown escape: ' + repr(word))
        out.append(replacement)
        index += 2
    return bytes(out)


def to_bytes(word: str | bytes) -> bytes:
    if isinstance(word, bytes):
        return word
    return os.fsencode(word)


def record_line(words: list[str | bytes]) -> bytes:
    """One record: the escaped words joined by single spaces, without the newline."""
    escaped: list[bytes] = []
    word: str | bytes
    for word in words:
        escaped.append(escape_word(to_bytes(word)))
    line: bytes = b' '.join(escaped)
    try:
        line.decode('utf-8')
    except UnicodeDecodeError:
        fail('a record is not UTF-8: ' + repr(line[:200]))
    return line


def parse_line(line: bytes) -> list[bytes]:
    """The unescaped words of one record line (no newline). An empty line or a `#` line is no record."""
    words: list[bytes] = []
    if not line or line.startswith(b'#'):
        return words
    part: bytes
    for part in line.split(b' '):
        words.append(unescape_word(part))
    return words


def read_records(path: Path) -> list[list[bytes]]:
    """Every record of a record file, in file order; a missing file is a named failure."""
    if not path.is_file():
        fail('no record file at ' + str(path))
    records: list[list[bytes]] = []
    raw: bytes
    for raw in path.read_bytes().split(b'\n'):
        words: list[bytes] = parse_line(raw)
        if words:
            records.append(words)
    return records


def write_atomically(path: Path, data: bytes) -> None:
    """Writes data under a temporary name beside path and renames it over path."""
    path.parent.mkdir(parents=True, exist_ok=True)
    handle: int
    temporary: str
    handle, temporary = tempfile.mkstemp(prefix='.' + path.name + '.', dir=str(path.parent))
    try:
        with os.fdopen(handle, 'wb') as stream:
            stream.write(data)
        os.replace(temporary, str(path))
    except BaseException:
        Path(temporary).unlink(missing_ok=True)
        raise


def write_records(path: Path, lines: list[bytes]) -> None:
    data: bytes = b''
    if lines:
        data = b'\n'.join(lines) + b'\n'
    write_atomically(path, data)


def append_records(path: Path, lines: list[bytes]) -> None:
    """Appends lines to a record file shared by concurrent writers: opened with O_APPEND and
    written with one write call, so that a group of lines is never interleaved with another's."""
    data: bytes = b'\n'.join(lines) + b'\n'
    handle: int = os.open(str(path), os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o644)
    try:
        written: int = os.write(handle, data)
        if written != len(data):
            fail('a short write to ' + str(path) + ': ' + str(written) + ' of ' + str(len(data)) + ' bytes')
    finally:
        os.close(handle)


def word_text(word: bytes) -> str:
    return word.decode('utf-8')


# ---------------------------------------------------------------------------------------------
# Digests and the store

ZSTD: str = '/usr/bin/zstd'


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def joined_digest(fields: list[bytes]) -> str:
    """SHA-256 of the fields joined by NUL bytes (no trailing NUL)."""
    return sha256_hex(b'\0'.join(fields))


class StoredFile:
    """One file placed in the store: the digest and size of its uncompressed bytes."""

    def __init__(self, digest: str, size: int) -> None:
        self.digest: str = digest
        self.size: int = size


def stored_path(places: Places, digest: str) -> Path:
    return places.store / digest[0:2] / (digest + '.zst')


def compress(data: bytes) -> bytes:
    completed: subprocess.CompletedProcess[bytes] = subprocess.run(
        [ZSTD, '-19', '--long', '-q', '-c'], input=data, capture_output=True, check=False)
    if completed.returncode != 0:
        fail('zstd failed to compress: ' + completed.stderr.decode('utf-8', 'replace').strip())
    return completed.stdout


def load_stored(places: Places, digest: str) -> bytes:
    """The uncompressed bytes of a stored file, checked against its digest."""
    path: Path = stored_path(places, digest)
    if not path.is_file():
        fail('the stored file ' + digest + ' is absent from the store')
    completed: subprocess.CompletedProcess[bytes] = subprocess.run(
        [ZSTD, '-d', '--long', '-q', '-c', str(path)], capture_output=True, check=False)
    if completed.returncode != 0:
        fail('zstd failed to decompress ' + str(path) + ': ' + completed.stderr.decode('utf-8', 'replace').strip())
    if sha256_hex(completed.stdout) != digest:
        fail('the stored file ' + str(path) + ' does not hold the bytes its name digests')
    return completed.stdout


def store_bytes(places: Places, data: bytes) -> StoredFile:
    """Places data in the store, compressed, under the SHA-256 of its uncompressed bytes unless
    already there; returns digest and uncompressed size."""
    digest: str = sha256_hex(data)
    target: Path = stored_path(places, digest)
    if not target.is_file():
        write_atomically(target, compress(data))
        os.chmod(target, 0o444)
    stored: StoredFile = StoredFile(digest, len(data))
    return stored


def store_file(places: Places, path: Path) -> StoredFile:
    data: bytes = path.read_bytes()
    stored: StoredFile = store_bytes(places, data)
    return stored


def file_record(stored: StoredFile, origin: str, path: str) -> bytes:
    return record_line(['file', stored.digest, str(stored.size), origin, path])


# ---------------------------------------------------------------------------------------------
# Stored commands

class StoredCommand:
    """A command as the corpus stores it: its working directory and argument vector, both with
    corpus paths tokenized."""

    def __init__(self, cwd: str, argv: list[str]) -> None:
        self.cwd: str = cwd
        self.argv: list[str] = argv


def command_file(command: StoredCommand) -> bytes:
    """The stored form of a command: the working directory on the first line, then one argument
    per line, each escaped as a record word and ending in a newline."""
    lines: list[bytes] = [escape_word(to_bytes(command.cwd)) + b'\n']
    argument: str
    for argument in command.argv:
        lines.append(escape_word(to_bytes(argument)) + b'\n')
    data: bytes = b''.join(lines)
    return data


def read_command(places: Places, digest: str) -> StoredCommand:
    data: bytes = load_stored(places, digest)
    lines: list[bytes] = data.split(b'\n')
    if not lines or not lines[0]:
        fail('the stored command ' + digest + ' has no working directory')
    argv: list[str] = []
    line: bytes
    for line in lines[1:]:
        if line:
            argv.append(os.fsdecode(unescape_word(line)))
    command: StoredCommand = StoredCommand(os.fsdecode(unescape_word(lines[0])), argv)
    return command


def command_identity(fields: list[str], command: StoredCommand) -> str:
    """SHA-256 of the fields, the working directory and every argument, joined by NUL."""
    parts: list[bytes] = []
    field: str
    for field in fields:
        parts.append(to_bytes(field))
    parts.append(to_bytes(command.cwd))
    argument: str
    for argument in command.argv:
        parts.append(to_bytes(argument))
    identity: str = joined_digest(parts)
    return identity


# ---------------------------------------------------------------------------------------------
# seed.lock

SEED_WORD_KINDS: tuple[str, ...] = ('compile', 'link', 'compile-cxx', 'link-cxx', 'link-sanitize')
TARGETS: tuple[str, ...] = ('x86_64-linux', 'aarch64-linux', 'x86_64-macos', 'aarch64-macos', 'x86_64-windows',
                            'aarch64-windows')


class SeedLock:
    """What the harness takes from seed.lock: its identity and the command words,
    words[kind][target] for the kinds of SEED_WORD_KINDS (mir/boot/SEED.md, "The command words")."""

    def __init__(self, identity: str, words: dict[str, dict[str, list[str]]]) -> None:
        self.identity: str = identity
        self.words: dict[str, dict[str, list[str]]] = words

    def command_words(self, kind: str, target: str) -> list[str]:
        """The words of one record; a record seed.lock lacks is a named failure."""
        found: list[str] | None = self.words[kind].get(target)
        if found is None:
            fail('seed.lock has no ' + kind + ' ' + target + ' record')
        return found

    def optional_words(self, kind: str, target: str) -> list[str]:
        """The words of one record, or none where seed.lock has no such record for the target
        (the C++ runtime words exist for the Linux targets only)."""
        found: list[str] | None = self.words[kind].get(target)
        if found is None:
            return []
        return found

    def triple(self, target: str) -> str:
        """The target triple the `compile` record names with --target=."""
        word: str
        for word in self.command_words('compile', target):
            if word.startswith('--target='):
                return word[len('--target='):]
        fail('seed.lock compile ' + target + ' names no --target')


def read_seed_lock(path: Path) -> SeedLock:
    """Reads the command-word records and the final `identity`. seed.lock's words carry no
    escapes and every path is absolute under the seed (mir/boot/SEED.md), so a record is split on
    single spaces and its words are taken as they are."""
    if not path.is_file():
        fail('no seed.lock at ' + str(path) + ' (the installed seed keeps its own; mir/boot/SEED.md)')
    identity: str = ''
    words_by_kind: dict[str, dict[str, list[str]]] = {}
    kind: str
    for kind in SEED_WORD_KINDS:
        words_by_kind[kind] = {}
    line: str
    for line in path.read_text(encoding='utf-8').split('\n'):
        words: list[str] = line.split(' ')
        if len(words) == 2 and words[0] == 'identity':
            identity = words[1]
        elif len(words) >= 2 and words[0] in words_by_kind:
            words_by_kind[words[0]][words[1]] = words[2:]
    if len(identity) != 64:
        fail('seed.lock at ' + str(path) + ' has no identity record')
    seed: SeedLock = SeedLock(identity, words_by_kind)
    return seed


# ---------------------------------------------------------------------------------------------
# Running under slot

def under_slot(places: Places, script: Path, argv: list[str]) -> None:
    """Re-executes this script under the yard's `slot` unless it already holds a slot (MIR_SLOT
    set), so that every compile the harness causes runs inside mir.slice with a slot's job count."""
    if os.environ.get('MIR_SLOT'):
        return
    if not places.slot.is_file():
        fail('no slot tool at ' + str(places.slot) + ' (mir/boot/YARD.md)')
    command: list[str] = [str(places.slot), '--', sys.executable, '-I', str(script)]
    command.extend(argv)
    sys.stdout.flush()
    sys.stderr.flush()
    os.execv(str(places.slot), command)


def slot_jobs() -> int:
    """The job count the held slot grants (MIR_JOBS); 1 when unset or unreadable."""
    text: str = os.environ.get('MIR_JOBS', '')
    jobs: int = 1
    if text.isdigit() and int(text) > 0:
        jobs = int(text)
    return jobs


def lowest_priority() -> None:
    """Puts this process, and every process it starts, in the idle scheduling class and at nice
    19. Linux derives the idle I/O class from SCHED_IDLE when no I/O priority was set
    (task_nice_ioclass), so disk work yields as well."""
    os.sched_setscheduler(0, os.SCHED_IDLE, os.sched_param(0))
    os.setpriority(os.PRIO_PROCESS, 0, 19)


# ---------------------------------------------------------------------------------------------
# Paths in commands

class PathTokens:
    """The absolute roots replaced by fixed tokens in a recorded command or path, so that an
    identity does not depend on where the yard lies.

    @BUILD@ is the configuration's build tree, @REPO@ its repository's work tree, @WORK@ the folder
    of every work tree (another repository's tree is @WORK@/<repo>), @CORPUS@ the corpus folder and
    @SEED@ the seed. The roots do not nest except @BUILD@ inside @CORPUS@ and @REPO@ inside @WORK@,
    which are replaced first."""

    def __init__(self, places: Places, repo: str, config: str) -> None:
        self.pairs: list[tuple[str, str]] = [
            (str(places.build_tree(repo, config)), '@BUILD@'),
            (str(places.work_tree(repo)), '@REPO@'),
            (str(places.work), '@WORK@'),
            (str(places.corpus), '@CORPUS@'),
            (str(places.seed), '@SEED@'),
        ]

    def tokenize(self, text: str) -> str:
        """Replaces every occurrence of a root that ends at a path boundary by its token."""
        root: str
        token: str
        for root, token in self.pairs:
            text = replace_root(text, root, token)
        return text

    def resolve(self, text: str) -> str:
        root: str
        token: str
        for root, token in self.pairs:
            text = text.replace(token, root)
        return text


def replace_root(text: str, root: str, token: str) -> str:
    """Replaces root by token wherever root is followed by '/', the end, or a character that
    cannot continue a path name, so that /x/work/stx never matches inside /x/work/stxlib."""
    out: list[str] = []
    start: int = 0
    while True:
        found: int = text.find(root, start)
        if found < 0:
            break
        end: int = found + len(root)
        boundary: bool = end == len(text) or not (text[end].isalnum() or text[end] in '_.-+')
        out.append(text[start:found])
        if boundary:
            out.append(token)
        else:
            out.append(root)
        start = end
    out.append(text[start:])
    result: str = ''.join(out)
    return result


# ---------------------------------------------------------------------------------------------
# Units

class Unit:
    """One translation unit as the index holds it."""

    def __init__(self, identity: str, repo: str, config: str, path: str, source_digest: str) -> None:
        self.identity: str = identity
        self.repo: str = repo
        self.config: str = config
        self.path: str = path
        self.source_digest: str = source_digest
        self.command_digest: str = ''


def read_units(places: Places) -> list[Unit]:
    """Every unit of every index units file, in index order (repository, configuration, file
    order), one per identity; the command is loaded on demand (read_command)."""
    units: list[Unit] = []
    by_identity: dict[str, Unit] = {}
    root: Path = places.index / 'units'
    if not root.is_dir():
        fail('no unit index at ' + str(root) + ': run assemble.py sources first')
    paths: list[Path] = sorted(root.glob('*/*.units'))
    path: Path
    for path in paths:
        record: list[bytes]
        for record in read_records(path):
            kind: bytes = record[0]
            if kind == b'unit' and len(record) == 6:
                identity: str = word_text(record[1])
                if identity not in by_identity:
                    unit: Unit = Unit(identity, word_text(record[2]), word_text(record[3]), word_text(record[4]),
                                      word_text(record[5]))
                    by_identity[identity] = unit
                    units.append(unit)
            elif kind == b'command' and len(record) == 3:
                owner: Unit | None = by_identity.get(word_text(record[1]))
                if owner is None:
                    fail('a command record precedes its unit in ' + str(path))
                owner.command_digest = word_text(record[2])
    return units


# ---------------------------------------------------------------------------------------------
# Depfiles

def depfile_paths(data: bytes) -> list[bytes]:
    """The prerequisites of the rules in a Make-format depfile as clang writes it: lines continued
    by backslash-newline, a space in a name written `\\ `, `#` as `\\#`, `$` as `$$`."""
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
        if word.endswith(b':'):
            after_target = True
            continue
        if after_target:
            prerequisites.append(word)
    return prerequisites
