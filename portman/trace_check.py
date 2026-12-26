#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Check Clang 23.1.7 C99 trace ordering independently of printed indentation.

  python3 -B portman/trace_check.py --control A/tree/bin/clang-23 \
      --candidate B/tree/bin/clang-23 --out FRESH --lock LOCK --blocks 10

Run on the compiler worker only. Each block is ABBA or BAAB, alternating.
Only trace-check.json is public. Keep raw traces, paths and logs private.
-cc1 uses a real file and a fresh process, whereas the upstream test uses
an in-memory file and a custom AST consumer in one process. Their frequencies
of rounded endpoints cannot be compared as performance measurements.
"""
from __future__ import annotations

import argparse
from collections import Counter
from dataclasses import dataclass
import json
import os
from pathlib import Path
import subprocess
import sys

from behavior import driver_pair, stage
import forge
from forge import require
from judge import check_driver

# Exact contents of TimeProfilerTest.ConstantEvaluationC99 in
# clang/unittests/Support/TimeProfilerTest.cpp, including the final spaces.
FIXTURE = 'clang-23.1.7-constant-evaluation-c99-v1'
SOURCE = b'\nstruct {\n  short quantval[4]; // 3rd line\n} value;\n    '
FLAGS = ('-cc1', '-std=c99', '-fsyntax-only', '-ftime-trace=trace.json',
         '-ftime-trace-granularity=0', '-ftime-trace-verbose', 'test.c')
LIMIT = 1 << 20
ICE = 'isIntegerConstantExpr'
OVERFLOW = 'EvaluateKnownConstIntCheckOverflow'
DECL = 'ParseDeclarationOrFunctionDefinition'
PENDING = 'PerformPendingInstantiations'
FRONTEND = 'Frontend'
EXECUTE = 'ExecuteCompiler'
CLOSE = (ICE, OVERFLOW, DECL, PENDING, FRONTEND, EXECUTE)
EXPECTED = {ICE: {'detail': '<test.c:3:18>'},
            OVERFLOW: {'detail': '<test.c:3:18>'},
            DECL: {'detail': 'test.c:2:1'}, PENDING: {}, EXECUTE: {}}


@dataclass(frozen=True)
class Span:
    name: str
    start: int
    end: int


def nonnegative(record: dict, key: str) -> int:
    value = record.get(key)
    require(type(value) is int and 0 <= value < 2**63, f'invalid {key}')
    return value


def close_order(document: dict, source: Path) -> tuple[list[Span], tuple[str, ...]]:
    """Validate the projection in emission order. Retain other scopes separately."""
    require(isinstance(document, dict), 'invalid trace document')
    events = document.get('traceEvents')
    require(isinstance(events, list) and len(events) <= 4096, 'invalid trace events')
    spans = []
    other = []
    thread = None
    for record in events:
        require(isinstance(record, dict), 'invalid event')
        name = record.get('name')
        require(isinstance(name, str) and name, 'missing event name')
        if name not in CLOSE:
            if record.get('ph') == 'X' and not name.startswith('Total '):
                other.append(name)
            continue
        require(record.get('ph') == 'X', 'expected a complete synchronous span')
        current = nonnegative(record, 'pid'), nonnegative(record, 'tid')
        if thread is None:
            thread = current
        require(thread == current, 'split across processes or threads')
        args = record.get('args', {})
        if name == FRONTEND:
            require(args in ({'file': source.name}, {'file': str(source)}),
                    'unexpected main-file spelling')
        else:
            require(args == EXPECTED[name], 'wrong detail or source coordinates')
        start = nonnegative(record, 'ts')
        end = start + nonnegative(record, 'dur')
        require(end < 2**63, 'out-of-range endpoint')
        spans.append(Span(name, start, end))

    # llvm/lib/Support/TimeProfiler.cpp appends X events as scopes end and
    # emits the vector in that order. This check includes events at ts == 0.
    require(tuple(item.name for item in spans) == CLOSE, 'changed scope list or close order')
    ice, overflow, decl, pending, frontend, execute = spans
    # SemaExpr.cpp sequences the two calls. Parser.cpp handles EOF after
    # the declaration, still inside ParseAST.cpp's Frontend scope. Projection
    # to integer microseconds preserves all these non-strict inequalities.
    require(execute.start <= frontend.start <= decl.start <= ice.start and
            ice.end <= overflow.start and overflow.end <= decl.end and
            decl.end <= pending.start and pending.end <= frontend.end <= execute.end,
            'impossible synchronous intervals')
    return spans, tuple(other)


def print_key(span: Span) -> tuple[int, int]:
    return span.start, -span.end


def indentation(spans: list[Span]) -> str:
    """Replay the upstream ordering on just the six verified scopes."""
    if any(span.start == 0 for span in spans):
        # The upstream helper removes every ts == 0, even a real span.
        return 'zero_start_dropped'
    ordered = sorted(reversed(spans), key=print_key)
    stack = []
    parents = {}
    for span in ordered:
        while stack:
            parent = stack[-1]
            if (parent.start <= span.start and span.end <= parent.end and
                    not (span.name == PENDING and len(stack) >= 2)):
                break
            stack.pop()
        parents[span.name] = stack[-1].name if stack else None
        stack.append(span)
    # Upstream displays pending work at depth one by special case.
    ice, overflow, _, pending, _, _ = spans
    if overflow.start == pending.start:
        # The last child and pending work can collapse onto the same
        # boundary. The helper sorts pending first, then pops the parent.
        return 'enclosing_tie'
    require(parents[EXECUTE] is None and parents[FRONTEND] == EXECUTE and
            parents[PENDING] == EXECUTE and parents[DECL] == FRONTEND,
            'unexpected enclosing projection')
    # A <= B <= C <= D. Sorting [A,B] and [C,D] can put the latter
    # first only when A == C (the first has collapsed to zero). With
    # A < C, apparent containment requires B == D, hence C == D too.
    if ice.start == overflow.start:
        require(parents[ICE] == OVERFLOW and parents[OVERFLOW] == DECL,
                'unexplained reversal')
        return 'ice_inside_overflow'
    if ice.end == overflow.end:
        require(parents[OVERFLOW] == ICE and parents[ICE] == DECL,
                'unexplained nesting')
        return 'overflow_inside_ice'
    require(parents[ICE] == parents[OVERFLOW] == DECL, 'unexplained order')
    return 'siblings'


def sample(root: Path, number: int, image: Path, source: Path) -> tuple[str, tuple[str, ...]]:
    """Use a single driver spelling. Each signed image stays immutable."""
    driver = root / 'driver/bin'
    incoming = driver / 'switch'
    # Consecutive equal roles share an inode. Renaming a second link
    # over that inode would be a no-op and leave the spare name occupied.
    if not (driver / 'clang-23').samefile(image):
        os.link(image, incoming)
        os.replace(incoming, driver / 'clang-23')
    require((driver / 'clang').samefile(image), 'wrong compiler')
    work = source.parent
    trace = work / 'trace.json'
    require(not os.path.lexists(trace) and source.stat().st_size == len(SOURCE)
            and source.read_bytes() == SOURCE, 'stale trace or changed input')
    prefix = root / 'private' / f'{number:06d}'
    env = dict(PATH='/usr/bin:/bin', HOME=str(work), TMPDIR=str(work),
               LC_ALL='C', TZ='UTC', SOURCE_DATE_EPOCH='1767225600')
    with prefix.with_suffix('.log').open('xb') as log:
        run = subprocess.run([driver / 'clang', *FLAGS], cwd=work, env=env,
                             stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                             timeout=30)
        require(run.returncode == 0 and log.tell() == 0, 'compiler error or diagnostics')
    require(not trace.is_symlink() and trace.is_file() and 0 < trace.stat().st_size <= LIMIT,
            'invalid trace file')
    saved = trace.rename(prefix.with_suffix('.json'))
    spans, other = close_order(json.loads(saved.read_bytes()), source)
    return indentation(spans), other


def check(root: Path, drivers: dict, blocks: int) -> dict:
    require(1 <= blocks <= 1000, 'expected 1 to 1000 blocks')
    private = root / 'private'
    private.mkdir()
    work = root / 'work'
    work.mkdir()
    source = work / 'test.c'
    source.write_bytes(SOURCE)
    images = {}
    counts = {}
    for role in ('stock', 'portman'):
        binary = stage(root, drivers[role])
        images[role] = private / role
        os.link(binary / 'clang-23', images[role])
        counts[role] = Counter()
    number = 0
    baseline = None
    for block in range(blocks):
        order = ('stock', 'portman') if block % 2 == 0 else ('portman', 'stock')
        for role in (*order, *reversed(order)):
            number += 1
            shape, other = sample(root, number, images[role], source)
            if baseline is None:
                baseline = other
            require(baseline == other, 'other synchronous scopes changed')
            counts[role][shape] += 1
        check_driver(root / 'driver', drivers[order[0]])
    for role, image in images.items():
        require(forge.digest(image) == drivers[role]['sha256'], 'changed staged compiler')
    require(drivers == driver_pair(Path(drivers['stock']['path']), Path(drivers['portman']['path'])),
            'changed toolchain')
    return dict(fixture=FIXTURE, invocations=number, blocks=blocks,
                additional_complete_scopes_per_call=len(baseline),
                all_close_orders_and_bounds_verified=True, projection=counts)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--control', type=Path, required=True)
    parser.add_argument('--candidate', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--lock', type=Path, required=True)
    parser.add_argument('--blocks', type=int, default=10)
    args = parser.parse_args()
    os.umask(0o077)
    with forge.reservation(args.lock):
        drivers = driver_pair(args.control, args.candidate)
        out = forge.fresh(args.out, args.control.resolve().parents[1],
                          args.candidate.resolve().parents[1])
        forge.publish(out / 'private-inputs.json', drivers)
        report = check(out, drivers, args.blocks)
        forge.publish(out / 'trace-check.json', report)
    print(json.dumps(report, sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f'trace check: {error}')
