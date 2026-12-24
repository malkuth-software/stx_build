"""oracle: the seed's reference answers, for corpus units and for inputs a test supplies.

    oracle <kind> [--target T] [--profile c11|c++20] [--command-of <unit-id>] [--again] [<input>...]
    oracle batch <kind> [--again] [unit-id...]

Installed by install.sh as $MIR_YARD/bin/oracle (tests reach it through $MIR_ORACLE); runs on the
build host only, under `python3 -I`. Every kind, its normal form, its seed route and its key are
specified in mir/boot/CORPUS.md, "Answers"; this program produces `raw-tokens` and `pp-tokens`
and refuses every other specified kind with exit status 2.

One request: the kind, the target (default x86_64-linux), the profile (default c++20) and either
inputs (the first is the translation unit; the others are placed beside it under their base
names), or a corpus unit (`--command-of`: its own source with its own command, or, given
inputs, the first input in place of its source). The answer is keyed by the SHA-256 of the kind,
the seed identity, the target, the profile, the command and the inputs (CORPUS.md, "The key"); an
answer already stored is returned without running the seed. The answer goes to standard output
with exit status 0; a rejection (itself the stored answer) prints the seed's diagnostics on
standard error with exit status 1. A refused request exits 2.

`batch` answers corpus units (every indexed unit when none is named) in parallel, up to MIR_JOBS,
at the lowest priority, and prints a summary. Both forms run the seed under the yard's `slot`
unless the caller already holds one (MIR_SLOT set); a stored answer needs no slot.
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
import time
import typing

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

PRODUCED: tuple[str, ...] = ('raw-tokens', 'pp-tokens')
SPECIFIED: tuple[str, ...] = ('diagnostics-text', 'ast-json', 'record-layout', 'mangled-names', 'float-literal-bits',
                              'asm-encode', 'disasm', 'object', 'object-dump', 'arg-placement', 'link', 'run')
# Profile: (driver in the seed's bin/, language words).
PROFILES: dict[str, tuple[str, tuple[str, ...]]] = {'c11': ('clang', ('-x', 'c', '-std=c11')),
                                                    'c++20': ('clang++', ('-x', 'c++', '-std=c++20'))}
DEFAULT_PROFILE: str = 'c++20'
DEFAULT_TARGET: str = 'x86_64-linux'
INPUT_TOKEN: str = '@INPUT@'
RUN_SECONDS: int = 1800
DIAGNOSTIC_LIMIT: int = 1024 * 1024
INPUT_LIMIT: int = 256 * 1024 * 1024
# One token record of the seed's dump, one line each (a newline inside a token is escaped):
# <kind> <spaces> '<escaped spelling>' <spaces> Loc=<...> [flags]. The kind is clang's token name
# (identifier, l_paren, raw_identifier, a keyword's own spelling such as _Bool). The spelling runs
# from the first quote after the kind to the leftmost quote followed by spaces and `Loc=<`: the
# non-greedy group.
RECORD: re.Pattern[bytes] = re.compile(rb"^(\S+)[ \t]+'(.*?)'[ \t]+Loc=<")
SPLIT_MARK: re.Pattern[bytes] = re.compile(rb"'[ \t]+Loc=<")
LOCATION: re.Pattern[bytes] = re.compile(rb"(.*?):([0-9]+):([0-9]+)>")
EOF_RECORD: re.Pattern[bytes] = re.compile(rb"^eof[ \t]+''")
ANNOTATION: re.Pattern[bytes] = re.compile(rb"^(annot_[A-Za-z0-9_]+)(?:[ \t]|$)")
# The dump's escapes and the bytes they stand for; \ooo (three octal digits) is any other byte.
DUMP_ESCAPES: dict[int, int] = {0x22: 0x22, 0x5C: 0x5C, 0x27: 0x27, 0x6E: 0x0A, 0x74: 0x09, 0x72: 0x0D, 0x61: 0x07,
                                0x62: 0x08, 0x66: 0x0C, 0x76: 0x0B}
OCTAL_DIGITS: bytes = b'01234567'
WHITESPACE: bytes = b' \t\x0b\x0c\r\n'
# Dependency-output words a preprocessing run drops: those standing alone and those taking the
# next word as their argument (also accepted joined, as -MFfile).
DEPENDENCY_WORDS: tuple[str, ...] = ('-MD', '-MMD', '-MP', '-M', '-MM', '-MG')
DEPENDENCY_ARGUMENT_WORDS: tuple[str, ...] = ('-MF', '-MT', '-MQ', '-MJ')
SEED_ENVIRONMENT: dict[str, str] = {'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}


# ---------------------------------------------------------------------------------------------
# Requests and their keys

class Request:
    """One question to the seed: kind, target, profile ('-' for a unit's own command), the
    command with corpus paths tokenized and inputs under @INPUT@, and the inputs by name."""

    def __init__(self, kind: str, target: str, profile: str, command: common.StoredCommand,
                 inputs: list[tuple[str, bytes]]) -> None:
        self.kind: str = kind
        self.target: str = target
        self.profile: str = profile
        self.command: common.StoredCommand = command
        self.inputs: list[tuple[str, bytes]] = inputs
        self.unit: str = '-'
        self.repo: str = '-'
        self.config: str = '-'
        self.key: str = ''


def request_key(seed_identity: str, request: Request) -> str:
    """SHA-256 of kind, seed identity, target, profile, working directory and every argument,
    joined by NUL; then, per input in order, NUL, its name, NUL, its length in decimal, NUL and
    its bytes. The lengths make the inputs' boundaries part of the key."""
    hasher: typing.Any = hashlib.sha256()
    fields: list[bytes] = [request.kind.encode('utf-8'), seed_identity.encode('ascii'), request.target.encode('utf-8'),
                           request.profile.encode('utf-8'), common.to_bytes(request.command.cwd)]
    argument: str
    for argument in request.command.argv:
        fields.append(common.to_bytes(argument))
    hasher.update(b'\0'.join(fields))
    name: str
    data: bytes
    for name, data in request.inputs:
        hasher.update(b'\0' + common.to_bytes(name) + b'\0' + str(len(data)).encode('ascii') + b'\0')
        hasher.update(data)
    return hasher.hexdigest()


def tokenize_seed(places: common.Places, words: list[str]) -> list[str]:
    tokens: common.PathTokens = common.PathTokens(places, '-', '-')
    out: list[str] = []
    word: str
    for word in words:
        out.append(tokens.tokenize(word))
    return out


def profile_command(places: common.Places, seed: common.SeedLock, kind: str, target: str, profile: str,
                    first_input: str) -> common.StoredCommand:
    """The command of a profile request: the profile's driver, the target's compile words (and
    for pp-tokens in C++ the target's compile-cxx words; for raw-tokens -nostdinc), the profile's
    language words and the first input, run in the inputs' folder."""
    driver: str = PROFILES[profile][0]
    words: list[str] = list(seed.command_words('compile', target))
    if kind == 'pp-tokens' and profile == 'c++20':
        words.extend(seed.optional_words('compile-cxx', target))
    if kind == 'raw-tokens':
        words.append('-nostdinc')
    argv: list[str] = ['@SEED@/bin/' + driver]
    argv.extend(tokenize_seed(places, words))
    argv.extend(PROFILES[profile][1])
    argv.append(INPUT_TOKEN + '/' + first_input)
    command: common.StoredCommand = common.StoredCommand(INPUT_TOKEN, argv)
    return command


def read_inputs(paths: list[str]) -> list[tuple[str, bytes]]:
    inputs: list[tuple[str, bytes]] = []
    names: set[str] = set()
    path_text: str
    for path_text in paths:
        path: Path = Path(path_text)
        if not path.is_file():
            common.fail('no input file ' + path_text)
        if path.stat().st_size > INPUT_LIMIT:
            common.fail('the input ' + path_text + ' exceeds ' + str(INPUT_LIMIT) + ' bytes')
        if path.name in names:
            common.fail('two inputs share the name ' + path.name)
        names.add(path.name)
        inputs.append((path.name, path.read_bytes()))
    return inputs


def unit_target(places: common.Places, unit: common.Unit) -> str:
    status: Path = places.status_index(unit.repo, unit.config)
    if status.is_file():
        record: list[bytes]
        for record in common.read_records(status):
            if record[0] == b'target' and len(record) == 2:
                return common.word_text(record[1])
    return DEFAULT_TARGET


def unit_profile(unit: common.Unit) -> str:
    return 'c11' if unit.path.endswith('.c') else 'c++20'


def unit_request(places: common.Places, seed: common.SeedLock, kind: str, unit: common.Unit,
                 inputs: list[tuple[str, bytes]]) -> Request:
    """The request for a corpus unit: pp-tokens runs the unit's own command (the first input in
    place of its source when inputs are given); raw-tokens lexes the unit's source, or the first
    input, under the profile of the unit's language."""
    target: str = unit_target(places, unit)
    request: Request
    if kind == 'raw-tokens':
        if not inputs:
            inputs = [(os.path.basename(unit.path), common.load_stored(places, unit.source_digest))]
        profile: str = unit_profile(unit)
        request = Request(kind, target, profile, profile_command(places, seed, kind, target, profile, inputs[0][0]),
                          inputs)
    else:
        command: common.StoredCommand = common.read_command(places, unit.command_digest)
        if inputs:
            argv: list[str] = list(command.argv)
            index: int = 0
            replaced: bool = False
            while index + 1 < len(argv):
                if argv[index] == '-c':
                    argv[index + 1] = INPUT_TOKEN + '/' + inputs[0][0]
                    replaced = True
                index += 1
            if not replaced:
                common.fail('the command of unit ' + unit.identity + ' names no source after -c')
            command = common.StoredCommand(command.cwd, argv)
        else:
            inputs = [(os.path.basename(unit.path), common.load_stored(places, unit.source_digest))]
        request = Request(kind, target, '-', command, inputs)
    request.unit = unit.identity
    request.repo = unit.repo
    request.config = unit.config
    return request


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
# The token dump and its normal forms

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
        simple: int | None = DUMP_ESCAPES.get(escaped[index + 1])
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


def normal_spelling(spelling: bytes) -> bytes:
    """A spelling in the answers' escaping: backslash written `\\\\`, newline `\\n`, every other
    byte raw."""
    escaped: bytes = spelling.replace(b'\\', b'\\\\').replace(b'\n', b'\\n')
    return escaped


def is_whitespace(spelling: bytes) -> bool:
    byte: int
    for byte in spelling:
        if byte not in WHITESPACE:
            return False
    return True


class DumpReduction:
    """The normal form written so far from one token dump, and what else the dump held."""

    def __init__(self) -> None:
        self.tokens: int = 0
        self.ended: bool = False
        self.malformed: str = ''
        self.diagnostics: bytearray = bytearray()


def add_diagnostic(reduction: DumpReduction, raw: bytes) -> None:
    if len(reduction.diagnostics) < DIAGNOSTIC_LIMIT:
        reduction.diagnostics.extend(raw)


def reduce_dump(stream: typing.BinaryIO, answer: typing.BinaryIO, raw_tokens: bool) -> DumpReduction:
    """Reads the seed's token dump line by line and writes one normal-form line per token:
    pp-tokens `<spelling>`; raw-tokens `<kind> <line> <column> <spelling>`, without the `unknown`
    tokens whose spelling is only whitespace. The eof record ends the dump and is not a token. A
    line that is no record is a diagnostic. An annotation token (no spelling) is written as
    `@<kind>`. A record whose remainder holds a second quote followed by spaces and `Loc=<` is
    ambiguous (a literal containing that text) and rejects the unit, so that no spelling is ever
    cut at the wrong quote unseen."""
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
            if annotation is not None and not raw_tokens:
                answer.write(b'@' + annotation.group(1) + b'\n')
                reduction.tokens += 1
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
        if not raw_tokens:
            answer.write(normal_spelling(spelling) + b'\n')
            reduction.tokens += 1
            continue
        kind: bytes = record.group(1)
        if kind == b'unknown' and is_whitespace(spelling):
            continue
        location: re.Match[bytes] | None = LOCATION.match(line, record.end())
        if location is None:
            reduction.malformed = 'malformed-dump'
            add_diagnostic(reduction, raw)
            return reduction
        answer.write(kind + b' ' + location.group(2) + b' ' + location.group(3) + b' ' + normal_spelling(spelling)
                     + b'\n')
        reduction.tokens += 1
    return reduction


# ---------------------------------------------------------------------------------------------
# Producing one answer

class Runs:
    """The exit status of each seed run of a request, in order, and its diagnostics."""

    def __init__(self) -> None:
        self.statuses: list[tuple[str, int]] = []
        self.diagnostics: bytearray = bytearray()


def run_capture(argv: list[str], cwd: str, output: Path, runs: Runs, name: str) -> int:
    with output.open('wb') as out:
        try:
            completed: subprocess.CompletedProcess[bytes] = subprocess.run(
                argv, cwd=cwd, stdout=out, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL, env=SEED_ENVIRONMENT,
                timeout=RUN_SECONDS, check=False)
            status: int = completed.returncode
            runs.diagnostics.extend(completed.stderr[:DIAGNOSTIC_LIMIT])
        except subprocess.TimeoutExpired:
            runs.diagnostics.extend(b'oracle: the ' + name.encode() + b' run exceeded ' + str(RUN_SECONDS).encode()
                                    + b' seconds\n')
            status = 124
    runs.statuses.append((name, status))
    return status


def run_dump(argv: list[str], cwd: str, answer_path: Path, raw_tokens: bool, runs: Runs, name: str) -> DumpReduction:
    with answer_path.open('wb') as answer:
        process: subprocess.Popen[bytes] = subprocess.Popen(
            argv, cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
            env=SEED_ENVIRONMENT)
        stream: typing.BinaryIO = typing.cast(typing.BinaryIO, process.stderr)
        reduction: DumpReduction = reduce_dump(stream, answer, raw_tokens)
        if reduction.malformed:
            process.kill()
        add_diagnostic(reduction, stream.read())
        try:
            status: int = process.wait(timeout=RUN_SECONDS)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            status = 124
    runs.statuses.append((name, status))
    runs.diagnostics.extend(reduction.diagnostics)
    return reduction


def resolve_command(places: common.Places, request: Request, inputs_dir: Path) -> tuple[str, list[str]]:
    tokens: common.PathTokens = common.PathTokens(places, request.repo, request.config)
    argv: list[str] = []
    argument: str
    for argument in request.command.argv:
        argv.append(tokens.resolve(argument.replace(INPUT_TOKEN, str(inputs_dir))))
    cwd: str = tokens.resolve(request.command.cwd.replace(INPUT_TOKEN, str(inputs_dir)))
    return cwd, argv


def produce(places: common.Places, seed_identity: str, request: Request) -> tuple[str, str]:
    """Runs the seed for one request and writes its answer record; returns (key, result). The
    answer, its diagnostics, its depfile, its inputs and its command are stored by content; the
    record answers/<kind>/<key> is written last, so a record names a complete answer."""
    started: float = time.monotonic()
    scratch: Path = places.scratch / 'oracle' / (request.key + '-' + str(os.getpid()))
    shutil.rmtree(scratch, ignore_errors=True)
    inputs_dir: Path = scratch / 'inputs'
    inputs_dir.mkdir(parents=True)
    input_lines: list[bytes] = []
    name: str
    data: bytes
    for name, data in request.inputs:
        (inputs_dir / name).write_bytes(data)
        stored_input: common.StoredFile = common.store_bytes(places, data)
        input_lines.append(common.record_line(['input', name, stored_input.digest, str(stored_input.size)]))
    command_digest: str = common.store_bytes(places, common.command_file(request.command)).digest
    cwd: str
    argv: list[str]
    cwd, argv = resolve_command(places, request, inputs_dir)
    base: list[str] = strip_output_words(argv)
    runs: Runs = Runs()
    answer_path: Path = scratch / 'answer'
    depfile_path: Path = scratch / 'unit.d'
    result: list[str] = ['result', 'accepted']
    tokens: int = 0
    if request.kind == 'pp-tokens':
        preprocess: int = run_capture([*base, '-E', '-MD', '-MF', str(depfile_path)], cwd, scratch / 'unit.i', runs,
                                      'preprocess')
        if preprocess != 0:
            result = ['result', 'rejected', 'preprocess-status']
        else:
            reduction: DumpReduction = run_dump([*base, '-Xclang', '-dump-tokens', '-fsyntax-only', '-w'], cwd,
                                                answer_path, False, runs, 'tokens')
            tokens = reduction.tokens
            result = judged(reduction, runs.statuses[-1][1], 'tokens-status')
    else:
        reduction = run_dump([*base, '-Xclang', '-dump-raw-tokens', '-fsyntax-only'], cwd, answer_path, True, runs,
                             'raw')
        tokens = reduction.tokens
        # The raw dump ends at the end of the seed's output with no eof record
        # (observed on the seed); a complete run with status 0 is a complete stream.
        result = judged(reduction, runs.statuses[-1][1], 'raw-status', False)
    record: list[bytes] = [
        common.record_line(['answer', '1']),
        common.record_line(['kind', request.kind]),
        common.record_line(['key', request.key]),
        common.record_line(['seed', seed_identity]),
        common.record_line(['target', request.target]),
        common.record_line(['profile', request.profile]),
        common.record_line(['unit', request.unit]),
        common.record_line(['repo', request.repo]),
        common.record_line(['config', request.config]),
        common.record_line(['command', command_digest]),
    ]
    record.extend(input_lines)
    run_name: str
    run_status: int
    for run_name, run_status in runs.statuses:
        record.append(common.record_line(['status', run_name, str(run_status)]))
    if result[1] == 'accepted':
        content: common.StoredFile = common.store_file(places, answer_path)
        record.append(common.record_line(['content', content.digest, str(content.size)]))
    else:
        record.append(common.record_line(['content', '-', '0']))
    diagnostics: common.StoredFile = common.store_bytes(places, bytes(runs.diagnostics))
    record.append(common.record_line(['diagnostics', diagnostics.digest, str(diagnostics.size)]))
    if request.kind == 'pp-tokens' and depfile_path.is_file():
        depfile: common.StoredFile = common.store_file(places, depfile_path)
        record.append(common.record_line(['depfile', depfile.digest, str(depfile.size)]))
    record.append(common.record_line(['tokens', str(tokens)]))
    record.append(common.record_line(['seconds', '%.3f' % (time.monotonic() - started)]))
    record.append(common.record_line(result))
    common.write_records(places.answers / request.kind / request.key, record)
    shutil.rmtree(scratch, ignore_errors=True)
    return request.key, ' '.join(result[1:])


def judged(reduction: DumpReduction, status: int, status_reason: str, eof_required: bool = True) -> list[str]:
    if status != 0:
        return ['result', 'rejected', status_reason]
    if reduction.malformed:
        return ['result', 'rejected', reduction.malformed]
    if eof_required and not reduction.ended:
        return ['result', 'rejected', 'no-eof']
    return ['result', 'accepted']


def produce_task(task: tuple[common.Places, str, Request]) -> tuple[str, str]:
    """The worker entry of a batch: one request."""
    return produce(task[0], task[1], task[2])


def emit(places: common.Places, kind: str, key: str) -> int:
    """Writes a stored answer: its content on standard output and exit 0 when accepted, its
    diagnostics on standard error and exit 1 when rejected."""
    fields: dict[bytes, list[bytes]] = {}
    record: list[bytes]
    for record in common.read_records(places.answers / kind / key):
        fields[record[0]] = record[1:]
    diagnostics: bytes = common.load_stored(places, common.word_text(fields[b'diagnostics'][0]))
    if fields[b'result'][0] == b'accepted':
        sys.stdout.buffer.write(common.load_stored(places, common.word_text(fields[b'content'][0])))
        sys.stdout.buffer.flush()
        return 0
    sys.stderr.buffer.write(diagnostics)
    sys.stderr.buffer.write(b'oracle: rejected: ' + b' '.join(fields[b'result'][1:]) + b'\n')
    sys.stderr.buffer.flush()
    return 1


# ---------------------------------------------------------------------------------------------
# The commands

class Options:
    def __init__(self) -> None:
        self.target: str = DEFAULT_TARGET
        self.profile: str = DEFAULT_PROFILE
        self.command_of: str = ''
        self.again: bool = False
        self.seed_lock: str = ''
        self.rest: list[str] = []


def parse_options(argv: list[str]) -> Options:
    options: Options = Options()
    index: int = 0
    while index < len(argv):
        word: str = argv[index]
        if word in ('--target', '--profile', '--command-of', '--seed-lock'):
            if index + 1 >= len(argv):
                common.fail(word + ' lacks its value')
            value: str = argv[index + 1]
            if word == '--target':
                options.target = value
            elif word == '--profile':
                options.profile = value
            elif word == '--command-of':
                options.command_of = value
            else:
                options.seed_lock = value
            index += 2
            continue
        if word == '--again':
            options.again = True
        else:
            options.rest.append(word)
        index += 1
    if options.target not in common.TARGETS:
        common.fail('unknown target ' + options.target + '; the targets are ' + ', '.join(common.TARGETS))
    if options.profile not in PROFILES:
        common.fail('unknown profile ' + options.profile + '; the profiles are c11 and c++20')
    return options


def find_unit(places: common.Places, identity: str) -> common.Unit:
    unit: common.Unit
    for unit in common.read_units(places):
        if unit.identity == identity:
            return unit
    common.fail('no indexed unit has identity ' + identity)


def command_single(kind: str, argv: list[str]) -> int:
    options: Options = parse_options(argv)
    places: common.Places = common.default_places(options.seed_lock)
    seed: common.SeedLock = common.read_seed_lock(places.seed_lock)
    inputs: list[tuple[str, bytes]] = read_inputs(options.rest)
    request: Request
    if options.command_of:
        request = unit_request(places, seed, kind, find_unit(places, options.command_of), inputs)
    else:
        if not inputs:
            common.fail('no input given (or --command-of <unit-id>)')
        request = Request(kind, options.target, options.profile,
                          profile_command(places, seed, kind, options.target, options.profile, inputs[0][0]), inputs)
    request.key = request_key(seed.identity, request)
    if options.again or not (places.answers / kind / request.key).is_file():
        common.under_slot(places, Path(__file__).resolve(), sys.argv[1:])
        produce(places, seed.identity, request)
    status: int = emit(places, kind, request.key)
    return status


def command_batch(argv: list[str]) -> int:
    if not argv or argv[0] not in PRODUCED:
        if argv and argv[0] in SPECIFIED:
            return refuse(argv[0])
        common.fail('usage: oracle batch <raw-tokens|pp-tokens> [--again] [unit-id...]')
    kind: str = argv[0]
    options: Options = parse_options(argv[1:])
    places: common.Places = common.default_places(options.seed_lock)
    common.under_slot(places, Path(__file__).resolve(), sys.argv[1:])
    common.lowest_priority()
    seed: common.SeedLock = common.read_seed_lock(places.seed_lock)
    wanted: set[str] = set(options.rest)
    known: set[str] = set()
    tasks: list[tuple[common.Places, str, Request]] = []
    keys: set[str] = set()
    unit: common.Unit
    for unit in common.read_units(places):
        known.add(unit.identity)
        if wanted and unit.identity not in wanted:
            continue
        request: Request = unit_request(places, seed, kind, unit, [])
        request.key = request_key(seed.identity, request)
        if request.key in keys:
            continue
        keys.add(request.key)
        if not options.again and (places.answers / kind / request.key).is_file():
            continue
        tasks.append((places, seed.identity, request))
    identity: str
    for identity in wanted:
        if identity not in known:
            common.fail('no indexed unit has identity ' + identity)
    jobs: int = common.slot_jobs()
    print('oracle: ' + kind + ': ' + str(len(tasks)) + ' requests to answer, ' + str(jobs) + ' at a time', flush=True)
    rejected: int = 0
    done: int = 0
    context: multiprocessing.context.BaseContext = multiprocessing.get_context('fork')
    with concurrent.futures.ProcessPoolExecutor(max_workers=jobs, mp_context=context) as pool:
        futures: list[concurrent.futures.Future[tuple[str, str]]] = []
        task: tuple[common.Places, str, Request]
        for task in tasks:
            futures.append(pool.submit(produce_task, task))
        future: concurrent.futures.Future[tuple[str, str]]
        for future in concurrent.futures.as_completed(futures):
            key_done: str
            outcome: str
            key_done, outcome = future.result()
            done += 1
            if outcome != 'accepted':
                rejected += 1
                print('oracle: ' + kind + ' ' + key_done + ' ' + outcome, flush=True)
            if done % 500 == 0:
                print('oracle: ' + str(done) + ' of ' + str(len(tasks)) + ' answered, ' + str(rejected) + ' rejected',
                      flush=True)
    print('oracle: ' + kind + ': ' + str(done) + ' answered, ' + str(rejected) + ' rejected', flush=True)
    return 1 if rejected else 0


def refuse(kind: str) -> int:
    print('kind ' + kind + ' is specified but not yet produced; ask MIR.Boot', file=sys.stderr, flush=True)
    return 2


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    if argv[0] == 'batch':
        return command_batch(argv[1:])
    if argv[0] in SPECIFIED:
        return refuse(argv[0])
    if argv[0] not in PRODUCED:
        print('oracle: unknown kind ' + argv[0] + '\n' + __doc__, file=sys.stderr)
        return 2
    status: int = command_single(argv[0], argv[1:])
    return status


if __name__ == '__main__':
    common.run_main(main)
