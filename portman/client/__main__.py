# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Run noninteractive Clang3 jobs over one private service connection."""
from __future__ import annotations

import argparse
import asyncio
from collections.abc import Iterator
import json
from pathlib import Path
import sys

from . import ALIASES, SUBMIT_LIMIT, TOOLS, ProtocolError, Reason, Session, Tag


def commands(options: argparse.Namespace) -> Iterator[list[str]]:
    if not options.jobs:
        yield options.command
        return
    with options.jobs.open("rb") as stream:
        while line := stream.readline(SUBMIT_LIMIT + 1):
            if len(line) > SUBMIT_LIMIT:
                raise ValueError("job line too long")
            job = json.loads(line.decode("utf-8"))
            if not isinstance(job, list) or not job or not all(isinstance(word, str) for word in job):
                raise ValueError("expected one nonempty array of strings per line")
            yield job


async def run(options: argparse.Namespace) -> int:
    async with Session(options.service, options.bin) as client:
        for command in commands(options):
            data = sys.stdin.buffer.read(SUBMIT_LIMIT + 1) if options.stdin else b""
            result = await client.run(command[0], command[1:], stdin=data, timeout_ms=options.timeout_ms)
            sys.stdout.buffer.write(result.stdout)
            sys.stdout.buffer.flush()
            sys.stderr.buffer.write(result.stderr)
            sys.stderr.buffer.flush()
            if result.tag == Tag.EXITED:
                if result.code:
                    return result.code
            elif result.tag == Tag.SIGNALLED:
                print(f"clang3-service: tool ended on signal {result.code}", file=sys.stderr)
                return 128 + result.code
            else:
                print(f"clang3-service: {result.tag.name} ({Reason(result.code).name})", file=sys.stderr)
                return 124 if result.tag == Tag.TIMED_OUT else 125
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--service", required=True, type=Path, help="absolute service executable")
    parser.add_argument("--bin", required=True, type=Path, help="absolute trusted tool directory")
    parser.add_argument("--timeout-ms", type=int, default=120000, help="deadline per job")
    parser.add_argument("--stdin", action="store_true", help="send bounded stdin for a single job")
    parser.add_argument("--jobs", type=Path, help="a JSON array of command words per line")
    parser.add_argument("command", nargs=argparse.REMAINDER, help="tool and its arguments")
    options = parser.parse_args()
    if bool(options.command) == bool(options.jobs) or (options.jobs and options.stdin):
        parser.error("use --jobs FILE or [--stdin] TOOL ARGS...")
    if options.command and options.command[0] not in (*TOOLS, *ALIASES):
        parser.error("unknown tool")
    try:
        return asyncio.run(run(options))
    except KeyboardInterrupt:
        return 130
    except (OSError, EOFError, ProtocolError, ValueError, RecursionError) as error:
        print(f"clang3-service: {error}", file=sys.stderr)
        return 125


if __name__ == "__main__":
    sys.exit(main())
