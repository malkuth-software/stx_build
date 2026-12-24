"""lock.py: print corpus.lock from the index assemble.py wrote.

Runs on the build host only: `python3 -I lock.py [--seed-lock <path>] > corpus.lock`; the integrator
commits the output as mir/boot/corpus.lock. The format is specified in mir/boot/CORPUS.md.

The lock is printed only when the index is complete: every pinned repository checked out at its
pin, every configuration of configs indexed (none waiting for a provider or failed at configure),
the headers read by preprocessing stored (assemble.py headers), the twelve judge files and MIR's own
sources stored, and every stored digest present in the store. Otherwise nothing is printed and the
missing pieces are listed on standard error (exit status 2).
"""
from __future__ import annotations

import hashlib
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

KINDS: tuple[bytes, ...] = (b'corpus', b'seed', b'repo', b'config', b'unit', b'command', b'file', b'conformance',
                            b'judge', b'mir')
JUDGE_COUNT: int = 12


class Collected:
    """Lock lines by kind, each set free of duplicates."""

    def __init__(self) -> None:
        self.lines: dict[bytes, set[bytes]] = {}
        kind: bytes
        for kind in KINDS:
            self.lines[kind] = set()
        self.missing: list[str] = []

    def add_record_file(self, path: Path, admitted: tuple[bytes, ...]) -> None:
        raw: bytes
        for raw in path.read_bytes().split(b'\n'):
            if not raw:
                continue
            kind: bytes = raw.split(b' ', 1)[0]
            if kind not in admitted:
                common.fail(str(path) + ' holds a ' + kind.decode('utf-8', 'replace') + ' record')
            self.lines[kind].add(raw)


def collect(places: common.Places) -> Collected:
    collected: Collected = Collected()
    seed: common.SeedLock = common.read_seed_lock(places.seed_lock)
    collected.lines[b'corpus'].add(common.record_line(['corpus', '1']))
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
    raw: bytes
    for raw in places.configs.read_bytes().split(b'\n'):
        words: list[bytes] = common.parse_line(raw)
        if not words or words[0] != b'config':
            continue
        repo = common.word_text(words[1])
        name: str = common.word_text(words[2])
        collected.lines[b'config'].add(common.record_line(['config', repo, name, common.sha256_hex(raw)]))
        units_index: Path = places.units_index(repo, name)
        status_index: Path = places.status_index(repo, name)
        if not units_index.is_file():
            reason: str = 'not assembled'
            if status_index.is_file():
                reason = status_index.read_text(encoding='utf-8').strip().replace('\n', '; ')
            collected.missing.append('configuration ' + repo + ' ' + name + ': ' + reason)
            continue
        collected.add_record_file(units_index, (b'unit', b'command', b'file'))
    headers: Path = places.index / 'headers.files'
    if headers.is_file():
        collected.add_record_file(headers, (b'file',))
    else:
        collected.missing.append('the headers read by preprocessing are not stored (oracle.py pp, then assemble.py headers)')
    archives: Path = places.index / 'archive'
    archive: Path
    for archive in sorted(archives.glob('*.records')) if archives.is_dir() else []:
        collected.add_record_file(archive, (b'file', b'conformance', b'judge'))
    if len(collected.lines[b'judge']) != JUDGE_COUNT:
        collected.missing.append('the twelve judge files are not stored (assemble.py archive <judge archive>)')
    mir: Path = places.index / 'mir.records'
    if mir.is_file():
        collected.add_record_file(mir, (b'mir',))
    else:
        collected.missing.append("MIR's own sources are not stored (assemble.py mir)")
    check_store(places, collected)
    return collected


def check_store(places: common.Places, collected: Collected) -> None:
    """Every digest a file, unit, command or mir record names must be a file in the store."""
    absent: int = 0
    example: str = ''
    kind: bytes
    for kind in (b'file', b'unit', b'command', b'mir'):
        line: bytes
        for line in collected.lines[kind]:
            words: list[bytes] = line.split(b' ')
            digest: str
            if kind == b'file':
                digest = common.word_text(words[1])
            elif kind == b'unit':
                digest = common.word_text(words[5])
            elif kind == b'command':
                digest = common.word_text(words[2])
            else:
                digest = common.word_text(words[2])
            if not (places.store / digest[0:2] / digest).is_file():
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
    hasher: 'hashlib._Hash' = hashlib.sha256()
    out: list[bytes] = []
    kind: bytes
    for kind in KINDS:
        line: bytes
        for line in sorted(collected.lines[kind]):
            out.append(line + b'\n')
            hasher.update(line + b'\n')
    out.append(common.record_line(['identity', hasher.hexdigest()]) + b'\n')
    sys.stdout.buffer.write(b''.join(out))
    sys.stdout.buffer.flush()
    return 0


if __name__ == '__main__':
    common.run_main(main)
