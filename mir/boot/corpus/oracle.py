"""oracle.py: run the seed over the corpus and store its reference answers.

Runs on the build host only: `python3 -I oracle.py pp [--again] [unit-id...]`. The answers, their
normal forms and their keys are specified in mir/boot/CORPUS.md; this file implements the
preprocessing answer (`pp`), the only kind requested so far.

Unless it already holds a slot (MIR_SLOT set), the script re-executes itself under the yard's
`slot`, then puts itself in the idle scheduling class at nice 19 before starting any seed, so the
hours of oracle production take only processor time nothing else wants. Units run in parallel, up to
MIR_JOBS at a time, each in a worker process of its own.

For each unit (every indexed unit when none is named), and unless its answer exists (`--again`
produces it again):
  1. the preprocessing run: the unit's command with @REPO@, @BUILD@, @WORK@ and @CORPUS@ resolved,
     without its -c, its -o <file> and its dependency-output words, plus -E -MD -MF <depfile>, in
     the configure tree; its output is kept only when the unit is rejected, as a diagnostic;
  2. the token run: the same command with -Xclang -dump-tokens -fsyntax-only -w in place of -E
     and with no dependency output; the seed prints one token per line on standard error, its
     spelling C-escaped, which is decoded and reduced to the normal form as it streams;
  3. the answer and its .meta are written under temporary names and renamed, the .meta last, so a
     .meta names a complete answer.
A unit the seed rejects (either run exits non-zero, times out, the dump does not end in the eof
record, or a dump line is malformed or ambiguous) gets a .meta with `result rejected <reason>` and its diagnostics in <key>.diag, never
silence. The exit status is 0 when every unit was accepted, 1 when any was rejected.
"""
from __future__ import annotations

import concurrent.futures
import hashlib
import multiprocessing
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import typing

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

RUN_SECONDS: int = 1800
DIAGNOSTIC_LIMIT: int = 1024 * 1024
# One token record of the seed's dump, one line each (a newline inside a token is escaped):
# <kind> <spaces> '<escaped spelling>' <spaces> Loc=<...> [flags]. The kind is clang's token name
# (identifier, l_paren, a keyword's own spelling such as _Bool). The spelling runs from the first
# quote after the kind to the leftmost quote followed by spaces and `Loc=<`: the non-greedy group.
RECORD: re.Pattern[bytes] = re.compile(rb"^(\S+)[ \t]+'(.*?)'[ \t]+Loc=<")
SPLIT_MARK: re.Pattern[bytes] = re.compile(rb"'[ \t]+Loc=<")
EOF_RECORD: re.Pattern[bytes] = re.compile(rb"^eof[ \t]+''")
ANNOTATION: re.Pattern[bytes] = re.compile(rb"^(annot_[A-Za-z0-9_]+)(?:[ \t]|$)")
# The dump's escapes and the bytes they stand for; \ooo (three octal digits) is any other byte.
DUMP_ESCAPES: dict[int, int] = {0x22: 0x22, 0x5C: 0x5C, 0x27: 0x27, 0x6E: 0x0A, 0x74: 0x09, 0x72: 0x0D, 0x61: 0x07,
                                0x62: 0x08, 0x66: 0x0C, 0x76: 0x0B}
OCTAL_DIGITS: bytes = b'01234567'
# Dependency-output words the preprocessing run drops: those standing alone and those taking the
# next word as their argument (also accepted joined, as -MFfile).
DEPENDENCY_WORDS: tuple[str, ...] = ('-MD', '-MMD', '-MP', '-M', '-MM', '-MG')
DEPENDENCY_ARGUMENT_WORDS: tuple[str, ...] = ('-MF', '-MT', '-MQ', '-MJ')


# ---------------------------------------------------------------------------------------------
# Commands

def strip_output_words(argv: list[str]) -> list[str]:
    """argv without -c, -o <file> (or -o<file>) and the dependency-output words."""
    kept: list[str] = []
    index: int = 0
    while index < len(argv):
        word: str = argv[index]
        if word == '-c' or word in DEPENDENCY_WORDS:
            index += 1
            continue
        if word == '-o' or word in DEPENDENCY_ARGUMENT_WORDS:
            index += 2
            continue
        joined: bool = False
        prefix: str
        for prefix in ('-o', *DEPENDENCY_ARGUMENT_WORDS):
            if word.startswith(prefix) and len(word) > len(prefix) and not word.startswith('-objc'):
                joined = True
        if joined:
            index += 1
            continue
        kept.append(word)
        index += 1
    return kept


# ---------------------------------------------------------------------------------------------
# The token dump and its normal form

def decode_spelling(escaped: bytes) -> bytes | None:
    """The raw bytes of a dumped spelling: \\" \\\\ \\' \\n \\t \\r \\a \\b \\f \\v and \\ooo decoded,
    every other byte as it stands; None for an escape outside that set."""
    out: bytearray = bytearray()
    index: int = 0
    while index < len(escaped):
        byte: int = escaped[index]
        if byte != 0x5C:
            out.append(byte)
            index += 1
            continue
        if index + 1 >= len(escaped):
            return None
        following: int = escaped[index + 1]
        simple: int | None = DUMP_ESCAPES.get(following)
        if simple is not None:
            out.append(simple)
            index += 2
            continue
        digits: bytes = escaped[index + 1:index + 4]
        if len(digits) != 3 or digits[0] not in OCTAL_DIGITS or digits[1] not in OCTAL_DIGITS \
                or digits[2] not in OCTAL_DIGITS:
            return None
        value: int = int(digits.decode('ascii'), 8)
        if value > 0xFF:
            return None
        out.append(value)
        index += 4
    return bytes(out)


def normal_line(spelling: bytes) -> bytes:
    """One normal-form line: the spelling with backslash written `\\\\` and newline `\\n`."""
    escaped: bytes = spelling.replace(b'\\', b'\\\\').replace(b'\n', b'\\n')
    return escaped + b'\n'


class DumpReduction:
    """The normal form written so far from one token dump, and what else the dump held."""

    def __init__(self) -> None:
        self.tokens: int = 0
        self.ended: bool = False
        self.malformed: str = ''
        self.diagnostics: bytearray = bytearray()


def reduce_dump(stream: typing.BinaryIO, answer: typing.BinaryIO, hasher: typing.Any) -> DumpReduction:
    """Reads the seed's token dump line by line and writes one normal-form line per token to
    answer (hashing it as written). The eof record ends the dump and is not a token. A line that
    is no record is a diagnostic. An annotation token (no spelling) is written as `@<kind>`, which
    no preprocessing token's spelling can be. A record whose remainder holds a second quote
    followed by spaces and `Loc=<` is ambiguous (a literal containing that text) and rejects the
    unit, so that no spelling is ever cut at the wrong quote unseen."""
    reduction: DumpReduction = DumpReduction()
    raw: bytes
    for raw in stream:
        line: bytes = raw[:-1] if raw.endswith(b'\n') else raw
        if reduction.ended:
            add_diagnostic(reduction, raw)
            continue
        if EOF_RECORD.match(line) is not None:
            reduction.ended = True
            continue
        record: re.Match[bytes] | None = RECORD.match(line)
        if record is None:
            annotation: re.Match[bytes] | None = ANNOTATION.match(line)
            if annotation is not None:
                write_token(answer, hasher, b'@' + annotation.group(1), reduction)
            else:
                add_diagnostic(reduction, raw)
            continue
        if SPLIT_MARK.search(line, record.end()) is not None:
            reduction.malformed = 'ambiguous-dump'
            add_diagnostic(reduction, raw)
            return reduction
        spelling: bytes | None = decode_spelling(record.group(2))
        if spelling is None:
            reduction.malformed = 'malformed-dump'
            add_diagnostic(reduction, raw)
            return reduction
        write_token(answer, hasher, spelling, reduction)
    return reduction


def write_token(answer: typing.BinaryIO, hasher: typing.Any, spelling: bytes, reduction: DumpReduction) -> None:
    line: bytes = normal_line(spelling)
    answer.write(line)
    hasher.update(line)
    reduction.tokens += 1


def add_diagnostic(reduction: DumpReduction, raw: bytes) -> None:
    if len(reduction.diagnostics) < DIAGNOSTIC_LIMIT:
        reduction.diagnostics.extend(raw)


# ---------------------------------------------------------------------------------------------
# One unit

class Task:
    """What a worker needs for one unit; plain data, so it crosses into a worker process."""

    def __init__(self, unit: common.Unit, key: str, seed_identity: str, argv: list[str], cwd: str,
                 answers: str, scratch: str) -> None:
        self.unit: common.Unit = unit
        self.key: str = key
        self.seed_identity: str = seed_identity
        self.argv: list[str] = argv
        self.cwd: str = cwd
        self.answers: str = answers
        self.scratch: str = scratch


SEED_ENVIRONMENT: dict[str, str] = {'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}


def produce_pp_answer(task: Task) -> tuple[str, str]:
    """Runs both seed runs for one unit and writes its answer files; returns (key, result)."""
    answers: Path = Path(task.answers)
    scratch: Path = Path(task.scratch) / task.key
    shutil.rmtree(scratch, ignore_errors=True)
    scratch.mkdir(parents=True)
    depfile: Path = scratch / 'unit.d'
    preprocessed: Path = scratch / 'unit.i'
    diagnostics: bytearray = bytearray()
    base: list[str] = strip_output_words(task.argv)
    pp_argv: list[str] = [*base, '-E', '-MD', '-MF', str(depfile)]
    token_argv: list[str] = [*base, '-Xclang', '-dump-tokens', '-fsyntax-only', '-w']
    pp_status: int = run_preprocess(pp_argv, task.cwd, preprocessed, scratch / 'unit.err')
    diagnostics.extend((scratch / 'unit.err').read_bytes())
    token_status: int = -1
    result: list[str] = ['result', 'accepted']
    tokens: int = 0
    answer_digest: str = ''
    if pp_status != 0:
        result = ['result', 'rejected', 'preprocess-status']
    else:
        hasher: typing.Any = hashlib.sha256()
        answer_temporary: Path = scratch / 'answer'
        with answer_temporary.open('wb') as answer:
            reduction: DumpReduction
            token_status, reduction = run_tokens(token_argv, task.cwd, answer, hasher)
        diagnostics.extend(reduction.diagnostics)
        tokens = reduction.tokens
        if token_status != 0:
            result = ['result', 'rejected', 'tokens-status']
        elif reduction.malformed:
            result = ['result', 'rejected', reduction.malformed]
        elif not reduction.ended:
            result = ['result', 'rejected', 'no-eof']
        else:
            answer_digest = hasher.hexdigest()
            os.replace(answer_temporary, answers / task.key)
            os.replace(depfile, answers / (task.key + '.d'))
    if result[1] == 'rejected':
        (answers / task.key).unlink(missing_ok=True)
        if preprocessed.is_file():
            os.replace(preprocessed, answers / (task.key + '.i'))
    common.write_atomically(answers / (task.key + '.diag'), bytes(diagnostics))
    command_words: list[str | bytes] = ['command']
    command_words.extend(pp_argv)
    meta: list[bytes] = [
        common.record_line(['pp', '1']),
        common.record_line(['key', task.key]),
        common.record_line(['unit', task.unit.identity]),
        common.record_line(['repo', task.unit.repo]),
        common.record_line(['config', task.unit.config]),
        common.record_line(['path', task.unit.path]),
        common.record_line(['seed', task.seed_identity]),
        common.record_line(command_words),
        common.record_line(['status-preprocess', str(pp_status)]),
        common.record_line(['status-tokens', str(token_status)]),
        common.record_line(['tokens', str(tokens)]),
        common.record_line(['answer', answer_digest or '-']),
        common.record_line(result),
    ]
    common.write_records(answers / (task.key + '.meta'), meta)
    shutil.rmtree(scratch, ignore_errors=True)
    return task.key, ' '.join(result[1:])


def run_preprocess(argv: list[str], cwd: str, output: Path, errors: Path) -> int:
    with output.open('wb') as out, errors.open('wb') as err:
        try:
            completed: subprocess.CompletedProcess[bytes] = subprocess.run(
                argv, cwd=cwd, stdout=out, stderr=err, stdin=subprocess.DEVNULL, env=SEED_ENVIRONMENT,
                timeout=RUN_SECONDS, check=False)
        except subprocess.TimeoutExpired:
            err.write(b'oracle: the preprocessing run exceeded ' + str(RUN_SECONDS).encode() + b' seconds\n')
            return 124
    return completed.returncode


def run_tokens(argv: list[str], cwd: str, answer: typing.BinaryIO, hasher: typing.Any) -> tuple[int, DumpReduction]:
    process: subprocess.Popen[bytes] = subprocess.Popen(
        argv, cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
        env=SEED_ENVIRONMENT)
    stream: typing.BinaryIO = typing.cast(typing.BinaryIO, process.stderr)
    reduction: DumpReduction = reduce_dump(stream, answer, hasher)
    if reduction.malformed:
        process.kill()
    remainder: bytes = stream.read()
    add_diagnostic(reduction, remainder)
    try:
        status: int = process.wait(timeout=RUN_SECONDS)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
        status = 124
    return status, reduction


# ---------------------------------------------------------------------------------------------
# The command

def answer_key(seed_identity: str, unit_identity: str) -> str:
    """SHA-256 of `pp`, NUL, the seed identity, NUL, the unit identity."""
    key: str = common.joined_digest([b'pp', seed_identity.encode('ascii'), unit_identity.encode('ascii')])
    return key


def command_pp(places: common.Places, argv: list[str]) -> int:
    again: bool = False
    chosen: list[str] = []
    word: str
    for word in argv:
        if word == '--again':
            again = True
        else:
            chosen.append(word)
    seed: common.SeedLock = common.read_seed_lock(places.seed_lock)
    units: list[common.Unit] = common.read_units(places)
    wanted: set[str] = set(chosen)
    known: set[str] = set()
    answers: Path = places.answers / 'pp'
    scratch: Path = places.corpus / 'tmp' / 'oracle'
    answers.mkdir(parents=True, exist_ok=True)
    tasks: list[Task] = []
    unit: common.Unit
    for unit in units:
        known.add(unit.identity)
        if wanted and unit.identity not in wanted:
            continue
        key: str = answer_key(seed.identity, unit.identity)
        if not again and (answers / (key + '.meta')).is_file():
            continue
        tokens: common.PathTokens = common.PathTokens(places, unit.repo, unit.config)
        resolved: list[str] = []
        argument: str
        for argument in unit.argv:
            resolved.append(tokens.resolve(argument))
        cwd: str = str(places.build_tree(unit.repo, unit.config))
        tasks.append(Task(unit, key, seed.identity, resolved, cwd, str(answers), str(scratch)))
    for word in chosen:
        if word not in known:
            common.fail('no indexed unit has identity ' + word)
    jobs: int = common.slot_jobs()
    print('oracle: ' + str(len(tasks)) + ' units to answer, ' + str(jobs) + ' at a time', flush=True)
    rejected: int = 0
    done: int = 0
    context: multiprocessing.context.BaseContext = multiprocessing.get_context('fork')
    with concurrent.futures.ProcessPoolExecutor(max_workers=jobs, mp_context=context) as pool:
        futures: list[concurrent.futures.Future[tuple[str, str]]] = []
        task: Task
        for task in tasks:
            futures.append(pool.submit(produce_pp_answer, task))
        future: concurrent.futures.Future[tuple[str, str]]
        for future in concurrent.futures.as_completed(futures):
            key_done: str
            outcome: str
            key_done, outcome = future.result()
            done += 1
            if outcome != 'accepted':
                rejected += 1
                print('oracle: ' + key_done + ' ' + outcome, flush=True)
            if done % 500 == 0:
                print('oracle: ' + str(done) + ' of ' + str(len(tasks)) + ' answered, ' + str(rejected)
                      + ' rejected', flush=True)
    print('oracle: ' + str(done) + ' answered, ' + str(rejected) + ' rejected', flush=True)
    return 1 if rejected else 0


def main(argv: list[str]) -> int:
    seed_lock: str = ''
    if len(argv) >= 2 and argv[0] == '--seed-lock':
        seed_lock = argv[1]
        argv = argv[2:]
    if not argv or argv[0] != 'pp':
        print(__doc__, file=sys.stderr)
        return 2
    places: common.Places = common.default_places(seed_lock)
    common.under_slot(places, Path(__file__).resolve(), sys.argv[1:])
    common.lowest_priority()
    status: int = command_pp(places, argv[1:])
    return status


if __name__ == '__main__':
    common.run_main(main)
