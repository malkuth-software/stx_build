# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""One private Clang3 service for a sequence of noninteractive jobs."""
from __future__ import annotations

import asyncio
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from enum import IntEnum
import os
from pathlib import Path
import struct
from typing import BinaryIO

TOOLS = ("clang", "clang++", "clang-cl", "clang-cpp", "llc", "ld.lld")
ALIASES = {"clang3": "clang", "clang3++": "clang++"}
SUBMIT_LIMIT = 16 << 20
STREAM_LIMIT = 32 << 20
WORD_LIMIT = 1 << 20
COUNT_LIMIT = 16384
MAX_ID = (1 << 64) - 1
HEADER = struct.Struct("<IHHQ")
U32 = struct.Struct("<I")
U64 = struct.Struct("<Q")
COUNTERS = struct.Struct("<6Q")


class Tag(IntEnum):
    EXITED = 0
    SIGNALLED = 1
    REFUSED = 2
    CANCELLED = 3
    TIMED_OUT = 4
    FAILED = 5


class Reason(IntEnum):
    MALFORMED = 1
    LIMIT = 2
    ENCODING = 3
    DIRECTORY = 4
    ENVIRONMENT = 5
    TOOL = 6
    DEADLINE = 7
    MEMORY = 8
    LAUNCH = 9
    IO = 10
    WAIT = 11
    CANCELLED = 12
    TIMED_OUT = 13
    INTERNAL = 14


REASON_CODES = frozenset(int(item) for item in Reason)


@dataclass(frozen=True, slots=True)
class Result:
    job: int
    tag: Tag
    code: int
    stdout: bytes = b""
    stderr: bytes = b""


@dataclass(frozen=True, slots=True)
class Counters:
    submissions: int
    launches: int
    completions: int
    cancellations: int
    timeouts: int
    refusals: int


class ProtocolError(RuntimeError):
    """The service connection is no longer usable. A submitted job may have run."""


def _word(data: bytearray, word: str) -> None:
    if not isinstance(word, str) or len(word) > WORD_LIMIT or "\x00" in word:
        raise ValueError("invalid or oversized word")
    encoded = word.encode("utf-8")
    if len(encoded) > WORD_LIMIT or len(data) + 4 + len(encoded) > SUBMIT_LIMIT:
        raise ValueError("request exceeds the service limits")
    data.extend(U32.pack(len(encoded)))
    data.extend(encoded)


def _submission(tool: str, args: Sequence[str], cwd: str, env: Sequence[str] | None,
                stdin: bytes, timeout_ms: int) -> bytearray:
    name = ALIASES.get(tool, tool)
    if name not in TOOLS:
        raise ValueError("unknown tool")
    if not os.path.isabs(cwd):
        raise ValueError("the working directory must be absolute")
    if type(timeout_ms) is not int or not 1 <= timeout_ms <= 3600000:
        raise ValueError("timeout must be 1 to 3600000 milliseconds")
    if not isinstance(stdin, bytes) or len(stdin) > SUBMIT_LIMIT:
        raise ValueError("invalid or oversized input")
    for words in (args, env if env is not None else ()):
        if not isinstance(words, Sequence) or isinstance(words, (str, bytes)) or len(words) > COUNT_LIMIT:
            raise ValueError("expected a bounded sequence of words")
    count = 0xffffffff if env is None else len(env)
    data = bytearray(struct.pack("<4I", TOOLS.index(name), timeout_ms, len(args), count))
    _word(data, cwd)
    for word in args:
        _word(data, word)
    if env is not None:
        for entry in env:
            if not isinstance(entry, str) or entry.find("=") < 1:
                raise ValueError("invalid environment entry")
            _word(data, entry)
    if len(data) + 4 + len(stdin) > SUBMIT_LIMIT:
        raise ValueError("request exceeds the service limits")
    data.extend(U32.pack(len(stdin)))
    return data  # The caller writes stdin separately, avoiding an extra copy.


async def _header(reader: asyncio.StreamReader) -> tuple[int, int, int]:
    size, version, kind, job = HEADER.unpack(await reader.readexactly(HEADER.size))
    if version != 1:
        raise ProtocolError("unsupported service protocol")
    return kind, job, size


async def _terminal(reader: asyncio.StreamReader, job: int, size: int, accepted: bool) -> Result:
    if not 8 <= size <= 16 + 2 * STREAM_LIMIT:
        raise ProtocolError("invalid terminal size")
    raw, code = struct.unpack("<II", await reader.readexactly(8))
    try:
        tag = Tag(raw)
    except ValueError as error:
        raise ProtocolError("unknown terminal tag") from error
    if tag in (Tag.EXITED, Tag.SIGNALLED):
        if not accepted or size < 16 or (tag == Tag.SIGNALLED and code == 0):
            raise ProtocolError("invalid compiler outcome")
        out_size, = U32.unpack(await reader.readexactly(4))
        if out_size > STREAM_LIMIT or not 0 <= size - 16 - out_size <= STREAM_LIMIT:
            raise ProtocolError("invalid stdout length")
        out = await reader.readexactly(out_size)
        err_size, = U32.unpack(await reader.readexactly(4))
        if err_size != size - 16 - out_size:
            raise ProtocolError("invalid stderr length")
        err = await reader.readexactly(err_size)
        return Result(job, tag, code, out, err)
    if size != 8 or code not in REASON_CODES:
        raise ProtocolError("invalid service outcome")
    if not accepted and not (tag == Tag.REFUSED or (tag == Tag.FAILED and code == Reason.MEMORY)):
        raise ProtocolError("missing acceptance")
    if (tag == Tag.CANCELLED and code != Reason.CANCELLED or
            tag == Tag.TIMED_OUT and code != Reason.TIMED_OUT):
        raise ProtocolError("inconsistent service outcome")
    return Result(job, tag, code)


class Session:
    """Use as an async context manager on one event loop. One operation at a time.

    The caller owns stderr_file. No operation retries, even if the connection
    fails before acceptance. Keep cwd, the installation and its tools stable.
    """

    def __init__(self, service: Path, tool_dir: Path, *, stderr_file: BinaryIO | None = None,
                 service_env: Mapping[str, str] | None = None):
        if not service.is_absolute() or not tool_dir.is_absolute() or ".." in tool_dir.parts:
            raise ValueError("expected absolute service and tool paths")
        self._service = service
        self._tool_dir = tool_dir
        self._stderr = stderr_file
        self._environment = None if service_env is None else dict(service_env)
        self._process: asyncio.subprocess.Process | None = None
        self._used = False
        self._busy = False
        self._last = 0
        self._sequence = 0

    async def __aenter__(self) -> Session:
        if self._used:
            raise RuntimeError("one service process per session")
        self._used = True
        self._process = await asyncio.create_subprocess_exec(
            self._service, "--bin", self._tool_dir.as_posix(),
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
            stderr=self._stderr, env=self._environment)
        return self

    @property
    def pid(self) -> int:
        if self._process is None:
            raise RuntimeError("closed session")
        return self._process.pid

    def _begin(self) -> tuple[asyncio.StreamReader, asyncio.StreamWriter]:
        if self._busy:
            raise RuntimeError("another request is active")
        process = self._process
        if process is None or process.stdin is None or process.stdout is None:
            raise RuntimeError("closed session")
        if process.returncode is not None:
            raise ProtocolError("service exited prematurely")
        self._busy = True
        return process.stdout, process.stdin

    async def _abandon(self) -> None:
        process, self._process = self._process, None
        if process is None:
            return
        # Close the submitting end first so the service can cancel and reap its
        # own process group. Keep draining without retaining abandoned bytes.
        if process.stdin:
            process.stdin.close()
        try:
            async with asyncio.timeout(12):
                if process.stdout:
                    while await process.stdout.read(65536):
                        pass
                await process.wait()
        except (TimeoutError, OSError):
            if process.returncode is None:
                try:
                    process.kill()
                except ProcessLookupError:
                    pass
            async with asyncio.timeout(5):
                await process.wait()

    async def __aexit__(self, exc_type, exc, traceback) -> None:
        if exc_type is not None or self._process is None:
            await self._abandon()
            return
        try:
            reader, writer = self._begin()
            async with asyncio.timeout(15):
                writer.write(HEADER.pack(0, 1, 3, 0))
                await writer.drain()
                if await reader.read(1):
                    raise ProtocolError("unexpected output after the final reply")
                if await self._process.wait() != 0:
                    raise ProtocolError("unclean service shutdown")
                writer.close()
                self._process = None
        except BaseException:
            await self._abandon()
            raise

    async def counters(self) -> Counters:
        reader, writer = self._begin()
        try:
            async with asyncio.timeout(20):
                writer.write(HEADER.pack(0, 1, 5, 0))
                await writer.drain()
                if await _header(reader) != (131, 0, COUNTERS.size):
                    raise ProtocolError("invalid statistics header")
                return Counters(*COUNTERS.unpack(await reader.readexactly(COUNTERS.size)))
        except BaseException:
            await self._abandon()
            raise
        finally:
            self._busy = False

    async def run(self, tool: str, args: Sequence[str], *, cwd: str | Path | None = None,
                  env: Sequence[str] | None = None, stdin: bytes = b"", timeout_ms: int = 120000,
                  cancel: asyncio.Event | None = None) -> Result:
        """Return the unique result. env=None inherits. env=() passes no entries.

        Setting cancel requests cancellation once the service accepts the job.
        Task cancellation or a broken stream instead abandons the whole session.
        The service owns the job deadline. The extra budget bounds I/O and cleanup.
        """
        directory = os.getcwd() if cwd is None else os.fspath(cwd)
        if os.name == "nt" and isinstance(cwd, Path):
            directory = cwd.as_posix()
        data = _submission(tool, args, directory, env, stdin, timeout_ms)
        if self._last == MAX_ID:
            raise OverflowError("request IDs exhausted")
        reader, writer = self._begin()
        self._last += 1
        job = self._last
        accepted = False
        watcher = None
        try:
            async with asyncio.timeout(timeout_ms / 1000 + 30):
                writer.write(HEADER.pack(len(data) + len(stdin), 1, 1, job))
                writer.write(data)
                writer.write(stdin)
                async with asyncio.timeout(20):
                    await writer.drain()
                while True:
                    # A silent compiler must still be accompanied by service
                    # heartbeats. Limit a stalled peer independently of the job.
                    async with asyncio.timeout(20):
                        kind, reply_id, size = await _header(reader)
                    if kind == 130 and accepted and reply_id == 0 and size == 8:
                        async with asyncio.timeout(20):
                            sequence, = U64.unpack(await reader.readexactly(8))
                        if sequence <= self._sequence:
                            raise ProtocolError("out of order heartbeat")
                        self._sequence = sequence
                        writer.write(HEADER.pack(8, 1, 4, 0) + U64.pack(sequence))
                        await writer.drain()
                    elif reply_id != job:
                        raise ProtocolError("unexpected reply ID")
                    elif kind == 128 and size == 0 and not accepted:
                        accepted = True
                        if cancel is not None:
                            watcher = asyncio.create_task(_cancel(writer, job, cancel))
                    elif kind == 129:
                        async with asyncio.timeout(20):
                            result = await _terminal(reader, job, size, accepted)
                        if result.tag == Tag.FAILED and result.code == Reason.WAIT:
                            await self._abandon()
                        return result
                    else:
                        raise ProtocolError("unexpected frame")
        except BaseException:
            await self._abandon()
            raise
        finally:
            if watcher:
                watcher.cancel()
                await asyncio.gather(watcher, return_exceptions=True)
            self._busy = False


async def _cancel(writer: asyncio.StreamWriter, job: int, event: asyncio.Event) -> None:
    await event.wait()
    if not writer.is_closing():
        # A single small cancellation record fits the drained request stream.
        # A failure also wakes the request reader and abandons the connection.
        writer.write(HEADER.pack(0, 1, 2, job))
