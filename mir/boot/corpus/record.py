"""record.py: the launcher through which every compile, archive and link of a corpus build runs.

    record.py <compile|archive|link> -- <program> <argument>...

CMake names it as CMAKE_<LANG>_COMPILER_LAUNCHER (`compile`) and CMAKE_<LANG>_LINKER_LAUNCHER
(`link`), and the archiver wrapper $MIR_YARD/corpus/work/bin/record-ar runs it (`archive`);
assemble.py sets all three. It runs from the installed copy ($MIR_YARD/bin/corpus/, install.sh)
under `python3 -I`, on the build host only.

Environment: MIR_RECORD names the build as `<repo>/<config>`; MIR_YARD the yard. The record file
is $MIR_YARD/corpus/build/<repo>/<config>/record (mir/boot/CORPUS.md, "The record file").

The command runs first, with this process's standard streams and environment; its exit status is
this program's. Then one group of records is appended to the record file with O_APPEND in one
write call, so that concurrent compiles never interleave a group:
  <kind> <status> <cwd> <n> <NAME=VALUE> x n <program> <argument>...
                                   the command as run: its exit status, working directory, the
                                   n variables of its environment sorted by name, and its argv
  file <sha256> <size> <path>      after a successful compile, every file its depfile names, and
                                   after a successful link, every input its arguments name, that
                                   lies in the build tree and is no object, archive or shared
                                   object: stored by content, the path with @BUILD@, @REPO@ and
                                   @SEED@ in place of the roots
  link-expanded <status> <cwd> <0> <program> <argument>...
                                   after a successful link, the last job of the seed driver's
                                   `-###` expansion of the same command: the linker's own argv
A command that cannot start is recorded with status 127. Paths in the command records stay as
the build wrote them; assemble.py tokenizes them when it indexes the record file.
"""
from __future__ import annotations

import os
from pathlib import Path
import re
import shlex
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import corpus_common as common  # noqa: E402

KINDS: tuple[str, ...] = ('compile', 'archive', 'link')
PRODUCT_SUFFIXES: tuple[str, ...] = ('.o', '.obj', '.a', '.lib', '.so', '.dylib', '.dll', '.exe', '.pcm')
VERSIONED_SHARED: re.Pattern[str] = re.compile(r'\.so(\.[0-9]+)+$')


def depfile_of(argv: list[str]) -> str:
    """The depfile a compile writes (-MF <file> or -MF<file>), or '' when it names none."""
    index: int = 0
    while index < len(argv):
        word: str = argv[index]
        if word == '-MF' and index + 1 < len(argv):
            return argv[index + 1]
        if word.startswith('-MF') and len(word) > 3:
            return word[3:]
        index += 1
    return ''


def output_of(argv: list[str]) -> str:
    index: int = 0
    while index < len(argv):
        if argv[index] == '-o' and index + 1 < len(argv):
            return argv[index + 1]
        index += 1
    return ''


def is_product(path: str) -> bool:
    return path.endswith(PRODUCT_SUFFIXES) or VERSIONED_SHARED.search(path) is not None


def link_input_candidates(argv: list[str]) -> list[str]:
    """Every path a link argument may name: the argument itself, a response file (@file), the
    text after its first '=', and each comma-separated part of a -Wl, or -Xlinker word."""
    candidates: list[str] = []
    word: str
    for word in argv[1:]:
        candidates.append(word)
        if word.startswith('@'):
            candidates.append(word[1:])
        equals: int = word.find('=')
        if equals >= 0:
            candidates.append(word[equals + 1:])
        if word.startswith('-Wl,'):
            part: str
            for part in word[4:].split(','):
                candidates.append(part)
                inner: int = part.find('=')
                if inner >= 0:
                    candidates.append(part[inner + 1:])
    return candidates


def generated_records(places: common.Places, tokens: common.PathTokens, build: Path, cwd: str,
                      paths: list[str], excluded: set[str]) -> list[bytes]:
    """Stores every named file that lies in the build tree, is a regular file and is no product,
    and returns one `file` record for each."""
    records: list[bytes] = []
    seen: set[str] = set()
    root: str = str(build) + '/'
    text: str
    for text in paths:
        if not text:
            continue
        absolute: str = os.path.normpath(os.path.join(cwd, text))
        if absolute in seen or absolute in excluded or not absolute.startswith(root):
            continue
        seen.add(absolute)
        if is_product(absolute) or not os.path.isfile(absolute):
            continue
        stored: common.StoredFile = common.store_file(places, Path(absolute))
        records.append(common.record_line(['file', stored.digest, str(stored.size), tokens.tokenize(absolute)]))
    return records


def expanded_link(argv: list[str], cwd: str) -> tuple[int, list[str]]:
    """(status, argv of the last job) of the seed driver's `-###` expansion of a link command.
    The driver prints each job on standard error as one line of double-quoted arguments, with
    backslash escaping inside the quotes, which POSIX shell splitting reads exactly."""
    completed: subprocess.CompletedProcess[str] = subprocess.run(
        [*argv, '-###'], cwd=cwd, capture_output=True, text=True, check=False)
    last: list[str] = []
    line: str
    for line in completed.stderr.split('\n'):
        if line.startswith(' "'):
            last = shlex.split(line)
    status: int = completed.returncode
    if status == 0 and not last:
        status = 1
    return status, last


def main(argv: list[str]) -> int:
    if len(argv) < 3 or argv[0] not in KINDS or argv[1] != '--':
        print('usage: record.py <compile|archive|link> -- <program> <argument>...', file=sys.stderr)
        return 2
    kind: str = argv[0]
    command: list[str] = argv[2:]
    named: str = os.environ.get('MIR_RECORD', '')
    if named.count('/') != 1:
        print('record.py: MIR_RECORD must name the build as <repo>/<config>', file=sys.stderr)
        return 2
    repo: str
    config: str
    repo, config = named.split('/')
    places: common.Places = common.default_places('')
    record_file: Path = places.record_file(repo, config)
    cwd: str = os.getcwd()
    status: int
    try:
        status = subprocess.run(command, check=False).returncode
    except OSError:
        status = 127
    environment: list[str] = []
    name: str
    for name in sorted(os.environ):
        environment.append(name + '=' + os.environ[name])
    lines: list[bytes] = [common.record_line([kind, str(status), cwd, str(len(environment)), *environment, *command])]
    if status == 0 and kind != 'archive':
        build: Path = places.build_tree(repo, config)
        tokens: common.PathTokens = common.PathTokens(places, repo, config)
        excluded: set[str] = {str(record_file)}
        if kind == 'compile':
            depfile: str = depfile_of(command)
            if depfile:
                depfile_path: str = os.path.join(cwd, depfile)
                if os.path.isfile(depfile_path):
                    prerequisites: list[str] = []
                    word: bytes
                    for word in common.depfile_paths(Path(depfile_path).read_bytes()):
                        prerequisites.append(os.fsdecode(word))
                    lines.extend(generated_records(places, tokens, build, cwd, prerequisites, excluded))
        else:
            output: str = output_of(command)
            if output:
                excluded.add(os.path.normpath(os.path.join(cwd, output)))
            lines.extend(generated_records(places, tokens, build, cwd, link_input_candidates(command), excluded))
            expanded_status: int
            expanded: list[str]
            expanded_status, expanded = expanded_link(command, cwd)
            lines.append(common.record_line(['link-expanded', str(expanded_status), cwd, '0', *expanded]))
    common.append_records(record_file, lines)
    return status


if __name__ == '__main__':
    common.run_main(main)
