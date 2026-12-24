"""The shared vocabulary of the corpus harness: places, line records, digests and the store.

Runs on the build host only, under `python3 -I`, with the standard library alone. assemble.py,
oracle.py and lock.py import this file from their own directory (the one entry -I leaves out of
sys.path, which each of them puts back explicitly and alone).

Places (all under the yard, $MIR_YARD, default ~/mir):
  seed/                        the pinned seed (mir/boot/SEED.md); read only
  corpus/work/<repo>/          a clone of the repository at its pin, checked out detached
  corpus/configure/<repo>/<config>/   the configured build tree of one configuration
  corpus/provide/<repo>/<config>/     what a consumer configuration needs from a built provider
  corpus/store/<aa>/<sha256>   every stored file, by content (aa: the digest's first two hex digits)
  corpus/index/                the records assemble.py has established, which lock.py joins
  corpus/answers/<kind>/<key>  the oracle's answers (mir/boot/CORPUS.md)

Line records: UTF-8 text, one record per line, words separated by single spaces. A word is
escaped so that it holds no space, tab, newline or carriage return: backslash is written `\\\\`,
space `\\s`, tab `\\t`, newline `\\n`, carriage return `\\r`, and the empty word `\\e`. Words are
bytes on the way in; a word that is not UTF-8 is refused (a named failure), since every record
file is UTF-8.
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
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
        self.corpus: Path = yard / 'corpus'
        self.work: Path = self.corpus / 'work'
        self.configure: Path = self.corpus / 'configure'
        self.provide: Path = self.corpus / 'provide'
        self.store: Path = self.corpus / 'store'
        self.index: Path = self.corpus / 'index'
        self.answers: Path = self.corpus / 'answers'
        self.harness: Path = Path(__file__).resolve().parent
        self.pins: Path = self.harness / 'pins'
        self.configs: Path = self.harness / 'configs'
        self.seed_lock: Path = seed_lock
        self.mirrors: Path = Path('/srv/gf-mirror/current')

    def work_tree(self, repo: str) -> Path:
        return self.work / repo

    def build_tree(self, repo: str, config: str) -> Path:
        return self.configure / repo / config

    def units_index(self, repo: str, config: str) -> Path:
        return self.index / 'units' / repo / (config + '.units')

    def status_index(self, repo: str, config: str) -> Path:
        return self.index / 'units' / repo / (config + '.status')


def default_places(seed_lock_argument: str) -> Places:
    """The yard from $MIR_YARD (default ~/mir); seed.lock beside this harness unless named."""
    yard_text: str = os.environ.get('MIR_YARD', '')
    yard: Path = Path(yard_text) if yard_text else Path.home() / 'mir'
    seed_lock: Path = Path(__file__).resolve().parent.parent / 'seed.lock'
    if seed_lock_argument:
        seed_lock = Path(seed_lock_argument)
    places: Places = Places(yard.resolve(), seed_lock)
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


def word_text(word: bytes) -> str:
    return word.decode('utf-8')


# ---------------------------------------------------------------------------------------------
# Digests and the store

def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def joined_digest(fields: list[bytes]) -> str:
    """SHA-256 of the fields joined by NUL bytes (no trailing NUL)."""
    return sha256_hex(b'\0'.join(fields))


class StoredFile:
    """One file placed in the store: its digest and size in bytes."""

    def __init__(self, digest: str, size: int) -> None:
        self.digest: str = digest
        self.size: int = size


def store_bytes(places: Places, data: bytes) -> StoredFile:
    """Places data in the store under its SHA-256 unless already there; returns digest and size."""
    digest: str = sha256_hex(data)
    target: Path = places.store / digest[0:2] / digest
    if not target.is_file():
        write_atomically(target, data)
        os.chmod(target, 0o444)
    stored: StoredFile = StoredFile(digest, len(data))
    return stored


def store_file(places: Places, path: Path) -> StoredFile:
    data: bytes = path.read_bytes()
    stored: StoredFile = store_bytes(places, data)
    return stored


def stored_path(places: Places, digest: str) -> Path:
    return places.store / digest[0:2] / digest


def argument_file(argv: list[str]) -> bytes:
    """A unit's argument vector as it is stored: one escaped argument per line, each ending in a
    newline (an empty vector is an empty file)."""
    lines: list[bytes] = []
    argument: str
    for argument in argv:
        lines.append(escape_word(to_bytes(argument)) + b'\n')
    data: bytes = b''.join(lines)
    return data


def read_argument_file(places: Places, digest: str) -> list[str]:
    path: Path = stored_path(places, digest)
    if not path.is_file():
        fail('the stored argument vector ' + digest + ' is absent from the store')
    argv: list[str] = []
    line: bytes
    for line in path.read_bytes().split(b'\n'):
        if line:
            argv.append(os.fsdecode(unescape_word(line)))
    return argv


def file_record(stored: StoredFile, origin: str, path: str) -> bytes:
    return record_line(['file', stored.digest, str(stored.size), origin, path])


# ---------------------------------------------------------------------------------------------
# seed.lock

SEED_WORD_KINDS: tuple[str, ...] = ('compile', 'link', 'compile-cxx', 'link-cxx', 'link-sanitize')


class SeedLock:
    """What the harness takes from mir/boot/seed.lock: its identity and the command words,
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


def read_seed_lock(path: Path) -> SeedLock:
    """Reads the command-word records and the final `identity`. seed.lock's words carry no
    escapes and every path is absolute under the seed (mir/boot/SEED.md), so a record is split on
    single spaces and its words are taken as they are."""
    if not path.is_file():
        fail('no seed.lock at ' + str(path) + ' (mir/boot/seed.lock, written by the seed module)')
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
    """The absolute roots replaced by fixed tokens in a unit's command, longest root first, so
    that a unit's identity does not depend on where the yard lies.

    @BUILD@ is the unit's configure tree, @REPO@ its repository's work tree, @WORK@ the folder of
    every work tree (another repository's tree is @WORK@/<repo>), @CORPUS@ the corpus folder.
    The seed's paths stay absolute, as seed.lock spells them."""

    def __init__(self, places: Places, repo: str, config: str) -> None:
        self.pairs: list[tuple[str, str]] = [
            (str(places.build_tree(repo, config)), '@BUILD@'),
            (str(places.work_tree(repo)), '@REPO@'),
            (str(places.work), '@WORK@'),
            (str(places.corpus), '@CORPUS@'),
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


def unit_identity(repo: str, config: str, path: str, argv: list[str]) -> str:
    """SHA-256 of the repository, configuration, path and every argument, joined by NUL."""
    fields: list[bytes] = [to_bytes(repo), to_bytes(config), to_bytes(path)]
    argument: str
    for argument in argv:
        fields.append(to_bytes(argument))
    identity: str = joined_digest(fields)
    return identity


class Unit:
    """One translation unit as the index holds it."""

    def __init__(self, identity: str, repo: str, config: str, path: str, source_digest: str) -> None:
        self.identity: str = identity
        self.repo: str = repo
        self.config: str = config
        self.path: str = path
        self.source_digest: str = source_digest
        self.argv: list[str] = []


def read_units(places: Places) -> list[Unit]:
    """Every unit of every index units file, in index order (repository, configuration, file
    order), one per identity."""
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
                if not owner.argv:
                    owner.argv = read_argument_file(places, word_text(record[2]))
    return units
