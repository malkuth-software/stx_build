# Clang3 private service client

This standard-library client uses Python 3.11 or newer. Start it from the
STX.Build checkout. Set `SERVICE` to the absolute path of the
[service executable](../service/README.md) and `BIN` to the absolute path
of the installed compiler's tools. Keep both installations stable during use.

Use only trusted callers, tools and inputs. Compiler options can load and
execute code. The client starts one controller with inherited private pipes.
It opens no network connection. Each compiler job runs in a fresh child.

## Command line

```sh
python3 -B -m portman.client --service "$SERVICE" --bin "$BIN" clang3++ -std=c++20 -c example.cpp
printf 'int answer = 42;\n' | python3 -B -m portman.client --service "$SERVICE" --bin "$BIN" --stdin clang3 -x c -c - -o answer.o
```

Put client options before the tool name. Pass `clang`, `clang++`, `clang-cl`,
`clang-cpp`, `llc` or `ld.lld`. The spellings `clang3` and `clang3++` select
`clang` and `clang++` in the specified directory. The compiler receives the
remaining argument words unchanged. Standard input defaults to empty.
`--stdin` reads a finite byte sequence for one job. Use the native compiler
directly for interactive input, arbitrary inherited descriptors and
uncaptured output.

To reuse one controller, pass `--jobs jobs.jsonl`. Each line is an array of
argument words, starting with the tool name. For example, a two-line file can
compile and link an application in one session.

```jsonl
["clang++", "-std=c++20", "-c", "example.cpp", "-o", "example.o"]
["clang++", "example.o", "-o", "example"]
```

```sh
python3 -B -m portman.client --service "$SERVICE" --bin "$BIN" --jobs jobs.jsonl
```

The commands share the caller's working directory and inherited environment.
Each receives empty stdin. The client forwards the captured bytes of each
completed job to the corresponding output and error streams. Ordering within
each stream is preserved. The client stops at the first failure. Ordinary
compiler exit status is preserved. A signal maps to 128 plus its number,
a job timeout to 124 and a client or service error to 125. The
`--timeout-ms` option sets a deadline for each job, default 120000.

## Library

```python
import asyncio
import os
from pathlib import Path
from portman.client import Session, Tag

async def build():
    async with Session(Path(os.environ["SERVICE"]), Path(os.environ["BIN"])) as tools:
        for source in ("first.cpp", "second.cpp"):
            result = await tools.run("clang++", ["-std=c++20", "-c", source])
            if result.tag != Tag.EXITED or result.code:
                raise RuntimeError(result.tag.name, result.code, result.stderr)
        print(await tools.counters())

asyncio.run(build())
```

Run one operation at a time on one event loop. A job takes `cwd` as an
absolute path, `stdin` as bytes, and `env` as an ordered sequence of
`NAME=value` strings. The default `env=None` inherits the service's environment.
Passing `env=()` selects an empty one. An optional `service_env` mapping
controls the service's environment at startup. No request or response
content is logged by the client.

The result has `job`, `tag`, `code`, `stdout` and `stderr`. Exit and signal
results carry raw bytes and their native numeric code. The other tags use
a `Reason` code. A compiler error is a normal exit. The session remains usable
after a rejected request or ordinary compilation failure. Use an
`asyncio.Event` as the `cancel` argument to request cancellation upon or
after acceptance. The terminal result resolves a race with completion.
Cancelling the calling task, losing the pipe or receiving a malformed reply
retires the session. No failed submission is retried. If the reply was lost,
check for effects before attempting another operation.

The protocol bounds a request including stdin to 16 MiB, a UTF-8 word to
1 MiB, argument and environment counts to 16384 each, each reply stream to
32 MiB and a job to 1 through 3600000 ms. The operating system can impose
tighter bounds. The client also limits transport and shutdown waits.
The [wire contract](https://github.com/malkuth-software/notes/blob/stx_build/planning/portman/service.md)
defines the frame format and operation codes.

## Checking the service

Run the synthetic client tests with `python3 -B portman/tests/service/test_client.py`.
On the macOS Arm64 build worker use a fresh output directory outside the
checkout and the worker's shared measurement lock.

```sh
python3 -B portman/tests/service/verify.py --service "$SERVICE" --bin "$BIN" --out "$OUT" --lock "$LOCK"
```

Repeat with the sanitized controller and a separate fresh directory. The
oracle compares direct and served compiler outputs, then uses separate
temporary tool aliases for controlled process failures, cancellation and
stream saturation. It checks framing failures and peer loss independently
of the client. Keep raw logs private. Only the resulting `service.json`
contains the public summary.

SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
