"""lock.py: print corpus.lock from the index assemble.py wrote and the answers the oracle stored.

Runs on the build host only: `python3 -I lock.py [--seed-lock <path>] > corpus.lock`; the integrator
commits the output as mir/boot/corpus.lock. The format is specified in mir/boot/CORPUS.md.

The lock is printed only when the index is complete: every pinned repository checked out at its
pin, every enabled configuration of configs (none marked `wait`) built and indexed, the headers
read by preprocessing stored (assemble.py headers), the twelve judge files and MIR's own sources
stored, and every stored digest present in the store. Otherwise nothing is printed and the
missing pieces are listed on standard error (exit status 2).
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

KINDS: tuple[bytes, ...] = (b'corpus', b'seed', b'repo', b'config', b'unit', b'command', b'archive', b'link',
                            b'link-expanded', b'file', b'conformance', b'judge', b'mir', b'measure')
# The word of each kind that names a stored file.
DIGEST_WORD: dict[bytes, int] = {b'file': 1, b'unit': 5, b'command': 2, b'archive': 5, b'link': 5,
                                 b'link-expanded': 2, b'mir': 2}
UNIT_KINDS: tuple[bytes, ...] = (b'unit', b'command', b'archive', b'link', b'link-expanded', b'file')
JUDGE_COUNT: int = 12


class Collected:
    """Lock lines by kind, each set free of duplicates."""

    def __init__(self) -> None:
        self.lines: dict[bytes, set[bytes]] = {}
        kind: bytes
        for kind in KINDS:
            self.lines[kind] = set()
        self.missing: list[str] = []

    def add_record_file(self, path: Path, admitted: tuple[bytes, ...]) -> set[bytes]:
        """Adds a record file's lines; returns them."""
        added: set[bytes] = set()
        raw: bytes
        for raw in path.read_bytes().split(b'\n'):
            if not raw:
                continue
            kind: bytes = raw.split(b' ', 1)[0]
            if kind not in admitted:
                common.fail(str(path) + ' holds a ' + kind.decode('utf-8', 'replace') + ' record')
            self.lines[kind].add(raw)
            added.add(raw)
        return added


def line_digest(line: bytes) -> str:
    words: list[bytes] = line.split(b' ')
    return common.word_text(words[DIGEST_WORD[words[0]]])


def stored_bytes(places: common.Places, digests: set[str]) -> int:
    """The compressed size in the store of a set of stored files."""
    total: int = 0
    digest: str
    for digest in digests:
        path: Path = common.stored_path(places, digest)
        if path.is_file():
            total += path.stat().st_size
    return total


def configs_to_lock(places: common.Places) -> list[tuple[str, str, bytes]]:
    """(repo, name, config line) of every configuration not marked `wait`."""
    waiting: set[tuple[str, str]] = set()
    lines: list[tuple[str, str, bytes]] = []
    raw: bytes
    for raw in places.configs.read_bytes().split(b'\n'):
        words: list[bytes] = common.parse_line(raw)
        if len(words) >= 3 and words[0] == b'wait':
            waiting.add((common.word_text(words[1]), common.word_text(words[2])))
    for raw in places.configs.read_bytes().split(b'\n'):
        words = common.parse_line(raw)
        if len(words) >= 3 and words[0] == b'config':
            key: tuple[str, str] = (common.word_text(words[1]), common.word_text(words[2]))
            if key not in waiting:
                lines.append((key[0], key[1], raw))
    return lines


def collect_configs(places: common.Places, collected: Collected) -> None:
    repo: str
    name: str
    raw: bytes
    for repo, name, raw in configs_to_lock(places):
        collected.lines[b'config'].add(common.record_line(['config', repo, name, common.sha256_hex(raw)]))
        units_index: Path = places.units_index(repo, name)
        status_index: Path = places.status_index(repo, name)
        status: dict[bytes, list[bytes]] = {}
        if status_index.is_file():
            record: list[bytes]
            for record in common.read_records(status_index):
                status[record[0]] = record[1:]
        build: list[bytes] | None = status.get(b'build')
        if not units_index.is_file() or build is None or build[0] != b'0':
            reason: str = 'not built'
            if status_index.is_file():
                reason = status_index.read_text(encoding='utf-8').strip().replace('\n', '; ')
            collected.missing.append('configuration ' + repo + ' ' + name + ': ' + reason)
            continue
        added: set[bytes] = collected.add_record_file(units_index, UNIT_KINDS)
        digests: set[str] = set()
        line: bytes
        for line in added:
            digests.add(line_digest(line))
        collected.lines[b'measure'].add(common.record_line(
            ['measure', repo + '/' + name, str(stored_bytes(places, digests)), common.word_text(build[1])]))


def collect_answers(places: common.Places, collected: Collected) -> None:
    """One `measure <kind> <bytes> <seconds>` per kind of answer stored: the compressed size of
    its answer records and of the distinct stored files they name, and the wall time summed."""
    if not places.answers.is_dir():
        return
    kind_dir: Path
    for kind_dir in sorted(places.answers.iterdir()):
        if not kind_dir.is_dir():
            continue
        total: int = 0
        seconds: float = 0.0
        digests: set[str] = set()
        answer: Path
        for answer in kind_dir.iterdir():
            if answer.name.startswith('.') or not answer.is_file():
                continue
            total += answer.stat().st_size
            record: list[bytes]
            for record in common.read_records(answer):
                if record[0] in (b'content', b'diagnostics', b'depfile', b'command') and record[1] != b'-':
                    digests.add(common.word_text(record[1]))
                elif record[0] == b'input':
                    digests.add(common.word_text(record[2]))
                elif record[0] == b'seconds':
                    seconds += float(common.word_text(record[1]))
        total += stored_bytes(places, digests)
        collected.lines[b'measure'].add(common.record_line(['measure', kind_dir.name, str(total), '%.1f' % seconds]))


def collect(places: common.Places) -> Collected:
    collected: Collected = Collected()
    seed: common.SeedLock = common.read_seed_lock(places.seed_lock)
    collected.lines[b'corpus'].add(common.record_line(['corpus', '2']))
    collected.lines[b'seed'].add(common.record_line(['seed', seed.identity]))
    pins_commits: dict[str, str] = {}
    record: list[bytes]
    for record in common.read_records(places.pins):
        if record[0] == b'repo':
            pins_commits[common.word_text(record[1])] = common.word_text(record[2])
    repo: str
    for repo in pins_commits:
        repo_index: Path = places.index / 'repo' / (repo + '.repo')
        files_index: Path = places.index / 'repo' / (repo + '.files')
        if not repo_index.is_file() or not files_index.is_file():
            collected.missing.append('repository ' + repo + ' is not checked out (assemble.py sources)')
            continue
        recorded: list[list[bytes]] = common.read_records(repo_index)
        if common.word_text(recorded[0][2]) != pins_commits[repo]:
            collected.missing.append('repository ' + repo + ' was stored at ' + common.word_text(recorded[0][2])
                                     + ', not its pin ' + pins_commits[repo])
            continue
        collected.add_record_file(repo_index, (b'repo',))
        collected.add_record_file(files_index, (b'file',))
    collect_configs(places, collected)
    headers: Path = places.index / 'headers.files'
    if headers.is_file():
        collected.add_record_file(headers, (b'file',))
    else:
        collected.missing.append('the headers read by preprocessing are not stored '
                                 '(oracle batch pp-tokens, then assemble.py headers)')
    archives: Path = places.index / 'archive'
    if archives.is_dir():
        archive: Path
        for archive in sorted(archives.glob('*.records')):
            collected.add_record_file(archive, (b'file', b'conformance', b'judge'))
    if len(collected.lines[b'judge']) != JUDGE_COUNT:
        collected.missing.append('the twelve judge files are not stored (assemble.py archive <judge archive>)')
    mir: Path = places.index / 'mir.records'
    if mir.is_file():
        collected.add_record_file(mir, (b'mir',))
    else:
        collected.missing.append("MIR's own sources are not stored (assemble.py mir)")
    collect_answers(places, collected)
    check_store(places, collected)
    return collected


def check_store(places: common.Places, collected: Collected) -> None:
    """Every digest a record names must be a file in the store."""
    absent: int = 0
    example: str = ''
    kind: bytes
    for kind in DIGEST_WORD:
        line: bytes
        for line in collected.lines[kind]:
            digest: str = line_digest(line)
            if not common.stored_path(places, digest).is_file():
                absent += 1
                example = digest
    if absent:
        collected.missing.append(str(absent) + ' stored digests are absent from the store, for example ' + example)


def main(argv: list[str]) -> int:
    seed_lock: str = ''
    if len(argv) == 2 and argv[0] == '--seed-lock':
        seed_lock = argv[1]
    elif argv:
        print(__doc__, file=sys.stderr)
        return 2
    places: common.Places = common.default_places(seed_lock)
    collected: Collected = collect(places)
    if collected.missing:
        problem: str
        for problem in collected.missing:
            print('lock: ' + problem, file=sys.stderr)
        return 2
    # The identity covers every line but the measurements, which vary from run to run, as
    # seed.lock's identity leaves out its date.
    hasher: 'hashlib._Hash' = hashlib.sha256()
    out: list[bytes] = []
    kind: bytes
    for kind in KINDS:
        line: bytes
        for line in sorted(collected.lines[kind]):
            out.append(line + b'\n')
            if kind != b'measure':
                hasher.update(line + b'\n')
    out.append(common.record_line(['identity', hasher.hexdigest()]) + b'\n')
    sys.stdout.buffer.write(b''.join(out))
    sys.stdout.buffer.flush()
    return 0


if __name__ == '__main__':
    os.umask(0o022)
    common.run_main(main)
