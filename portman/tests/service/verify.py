#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""M4-only direct compiler, subprocess and independent wire checks.

python3 -B portman/tests/service/verify.py --service /path/clang3-service \
    --bin /path/to/bin --out FRESH --lock LOCK

Only service.json is suitable for publication. Use trusted tools. The temporary
test aliases never replace installed drivers. The fixture directory is private.
"""
from __future__ import annotations

import argparse
import asyncio
from contextlib import contextmanager
from dataclasses import asdict
import json
import os
from pathlib import Path
import platform
import select
import signal
import struct
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "portman"))
import forge
from forge import require
from portman.client import Counters, Reason, Session, Tag

CHILD = HERE / "child.py"
HEADER = struct.Struct("<IHHQ")
FIXTURE_ARGS = ["-I", "-S", str(CHILD)]


def environment(out):
    return dict(PATH="/usr/bin:/bin", TMPDIR=str(out), HOME=str(out), LC_ALL="C", TZ="UTC",
                PORTMAN_MARK="inherited", SOURCE_DATE_EPOCH="1767225600", ZERO_AR_DATE="1",
                CLANG_MODULE_CACHE_PATH=str(out / "modules"))


async def compare_tools(service, tools, cwd, log):
    """Use the same input spelling, working directory and resource prefix."""
    env = environment(cwd)
    (cwd / "sum.hpp").write_bytes(b"#pragma once\ninline int sum(int a, int b) { return a + b; }\n")
    (cwd / "mixed.cpp").write_bytes(
        b'#include "sum.hpp"\r\nint all(int x) { return sum(x, 42); }\r')
    (cwd / "inner.rsp").write_bytes(b"-std=c++20 -nostdinc -O2 -MD -MF job.d -c mixed.cpp -o job.o")
    (cwd / "outer.rsp").write_bytes(b"@inner.rsp")
    triple = "x86_64-unknown-linux-gnu"
    jobs = [
        ("clang++", ["@outer.rsp"], b"", 0, ["job.o", "job.d"]),
        ("clang", ["-x", "c", "-fsyntax-only", "-"], b"int broken( {\n", 1, []),
        ("clang", ["-c", "-O2", "-x", "c", "-o", "-", "-"], b"int x = 3;\n", 0, []),
        ("clang", ["-cc1", "-triple", triple, "-emit-llvm", "-o", "-", "-x", "c", "-"],
         b"unsigned example(unsigned x) { return x + 1; }\n", 0, []),
        ("clang", ["-cc1as", "-triple", triple, "-filetype", "obj", "-o", "-", "-"],
         b".text\n.globl test\ntest:\n  ret\n", 0, []),
        ("clang++", ["-std=c++20", "-nostdinc", "-x", "c++-header", "sum.hpp", "-o", "sum.pch"],
         b"", 0, ["sum.pch"]),
        ("clang++", ["-std=c++20", "-nostdinc", "-include-pch", "sum.pch",
                     "-c", "mixed.cpp", "-o", "pch.o"], b"", 0, ["pch.o"]),
        ("clang-cpp", ["-P", "-x", "c", "-"], b"#define N 43\nN\n", 0, []),
        ("clang-cl", ["--target=x86_64-pc-windows-msvc", "/nologo", "/X", "/c", "/TC",
                      "mixed.cpp", "/Fosample.obj"], b"", 0, ["sample.obj"]),
        ("llc", ["-mtriple=" + triple, "-filetype=obj", "-o", "-", "-"],
         b"define i32 @answer() { ret i32 42 }\n", 0, []),
        ("ld.lld", ["--version"], b"", 0, []),
    ]
    lines = []
    async with Session(service, tools, stderr_file=log, service_env=env) as client:
        first_pid = client.pid
        require(await client.counters() == Counters(0, 0, 0, 0, 0, 0), "dirty initial state")
        for number, (tool, args, data, status, products) in enumerate(jobs, 1):
            print("direct / service", number, tool, flush=True)
            direct = subprocess.run([tools / tool, *args], input=data, capture_output=True,
                                    cwd=cwd, env=env, timeout=45)
            require(direct.returncode == status, f"direct compiler failed case {number}")
            if status:
                require(b"error:" in direct.stderr, "missing direct rejection")
            elif not products:
                require(direct.stdout, "empty direct stream")
            expected = {}
            for product in products:
                path = cwd / product
                require(path.is_file() and path.stat().st_size, "empty direct product")
                expected[product] = (path.stat().st_mode, forge.digest(path))
                path.unlink()
            result = await client.run(tool, args, cwd=cwd, stdin=data, timeout_ms=45000)
            require(result.job == number and client.pid == first_pid, "changed session")
            require(result.tag == Tag.EXITED and result.code == status, f"bad outcome {number}")
            require(result.stdout == direct.stdout and result.stderr == direct.stderr,
                    f"stream difference {number}")
            for product in products:
                path = cwd / product
                require((path.stat().st_mode, forge.digest(path)) == expected[product],
                        f"product difference {number}")
            lines.append(dict(tool=tool, status=status, outputs=len(expected),
                              stdout=len(result.stdout), stderr=len(result.stderr)))
        counters = await client.counters()
        require(counters == Counters(len(jobs), len(jobs), len(jobs), 0, 0, 0), "compiler counters")
    return dict(jobs=lines, counters=asdict(counters))


async def wait_for_file(file):
    async with asyncio.timeout(8):
        while not file.exists():
            await asyncio.sleep(0.02)


async def processes(service, tools, cwd, log):
    async with Session(service, tools, stderr_file=log, service_env=environment(cwd)) as client:
        first = client.pid
        args = ["", "with spaces", '"quoted"', "λ", "-DURL=https://a/a/../b", "*", "$(exit 17)"]
        for values, expected in [(None, "inherited"), (["PORTMAN_MARK=local"], "local"), ([], None)]:
            reply = await client.run("clang", FIXTURE_ARGS + ["words", *args], cwd=cwd, env=values)
            require((reply.tag, reply.code) == (Tag.EXITED, 0), "words fixture failed")
            require(json.loads(reply.stdout) == [str(cwd), args, expected], "word or environment changed")
        reply = await client.run("llc", [], cwd=cwd, env=[])
        require((reply.tag, reply.code, reply.stdout, reply.stderr) == (Tag.EXITED, 0, b"", b""),
                "explicit empty environment was lost")
        reply = await client.run("ld.lld", [], cwd=cwd)
        require((reply.tag, reply.code) == (Tag.FAILED, Reason.LAUNCH), "missing tool")
        reply = await client.run("clang++", [], cwd=cwd)
        require((reply.tag, reply.code) == (Tag.FAILED, Reason.TOOL), "recursive service")
        data = bytes(range(256)) * 4096
        reply = await client.run("clang", FIXTURE_ARGS + ["duplex"], cwd=cwd, stdin=data)
        require((reply.tag, reply.code) == (Tag.EXITED, 0), "duplex fixture")
        require(reply.stdout == b"\0\xff" * 524288 + data and reply.stderr == b"\xff\0" * 524288,
                "duplex stream corruption")
        reply = await client.run("clang", FIXTURE_ARGS + ["no-input"], cwd=cwd, stdin=data)
        require((reply.tag, reply.code, reply.stderr) == (Tag.EXITED, 0, b"closed\x00early\xff"),
                "child ignored input")
        reply = await client.run("clang", FIXTURE_ARGS + ["heartbeat"], cwd=cwd)
        require((reply.tag, reply.code) == (Tag.EXITED, 7), "heartbeat or exit")
        reply = await client.run("clang", FIXTURE_ARGS + ["signal"], cwd=cwd)
        require((reply.tag, reply.code) == (Tag.SIGNALLED, signal.SIGTERM), "signal")
        reply = await client.run("clang", FIXTURE_ARGS + ["closed"], cwd=cwd, timeout_ms=500)
        require((reply.tag, reply.code) == (Tag.TIMED_OUT, Reason.TIMED_OUT), "closed pipes timeout")
        reply = await client.run("clang", FIXTURE_ARGS + ["overflow"], cwd=cwd, timeout_ms=20000)
        require((reply.tag, reply.code) == (Tag.FAILED, Reason.LIMIT), "stream bound")
        event = asyncio.Event()
        task = asyncio.create_task(client.run("clang", FIXTURE_ARGS + ["descendant"],
                                              cwd=cwd, timeout_ms=20000, cancel=event))
        try:
            await wait_for_file(cwd / "ready")
        finally:
            event.set()
            reply = await task
        require((reply.tag, reply.code) == (Tag.CANCELLED, Reason.CANCELLED), "cancel result")
        (cwd / "after").write_bytes(b"")
        await asyncio.sleep(0.25)
        require(not (cwd / "survived").exists(), "descendant still running")
        reply = await client.run("llc", [], cwd=cwd, env=["PORTMAN_ONLY=yes"])
        require((reply.tag, reply.code, reply.stdout) == (Tag.EXITED, 0, b"PORTMAN_ONLY=yes\n"),
                "session did not recover")
        require(client.pid == first, "service restarted")
        totals = await client.counters()
        require(totals == Counters(14, 12, 14, 1, 1, 0), f"unexpected counters {totals}")
    return asdict(totals)


def field(data):
    return struct.pack("<I", len(data)) + data


def frame(kind, job, data=b""):
    return HEADER.pack(len(data), 1, kind, job) + data


def submission(cwd, job, words):
    payload = struct.pack("<4I", 0, 35000, len(words), 0xffffffff)
    payload += field(os.fsencode(cwd)) + b"".join(field(item) for item in words) + field(b"")
    return frame(1, job, payload)


def exact(pipe, count):
    result = bytearray()
    deadline = time.monotonic() + 10
    while len(result) < count:
        left = deadline - time.monotonic()
        require(left > 0 and select.select([pipe], [], [], left)[0], "raw reply timed out")
        part = os.read(pipe.fileno(), count - len(result))
        require(part, "truncated reply from service")
        result.extend(part)
    return bytes(result)


def write_frame(pipe, data):
    require(len(data) <= 4096, "large raw test input")
    sent = 0
    deadline = time.monotonic() + 10
    while sent < len(data):
        left = deadline - time.monotonic()
        require(left > 0 and select.select([], [pipe], [], left)[1], "request write timed out")
        moved = os.write(pipe.fileno(), data[sent:])
        require(moved > 0, "short raw write")
        sent += moved


@contextmanager
def raw(service, tools, cwd, log):
    # The oracle constructs these frames directly, independently of Session.
    child = subprocess.Popen([service, "--bin", tools], cwd=cwd, env=environment(cwd),
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, bufsize=0)
    try:
        os.set_blocking(child.stdin.fileno(), False)
        yield child
    finally:
        child.stdin.close()
        child.stdout.close()
        try:
            child.wait(timeout=12)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait(timeout=5)
            raise


def late_controls(process, cwd, words):
    # Deliberately withhold acknowledgement until the first job settles.
    # During the second job, its predecessor's late controls must neither
    # cancel the new child nor satisfy its own outstanding heartbeat.
    args = words + [b"heartbeat-ok"]
    ping = HEADER.pack(8, 1, 130, 0)
    write_frame(process.stdin, submission(cwd, 1, args))
    require(exact(process.stdout, 16) == frame(128, 1), "missing first acceptance")
    require(exact(process.stdout, 16) == ping, "missing first heartbeat")
    retired = exact(process.stdout, 8)
    sequence, = struct.unpack("<Q", retired)
    require(sequence > 0, "zero heartbeat")
    require(exact(process.stdout, 32) == frame(129, 1, bytes(16)), "first job did not settle")
    write_frame(process.stdin, submission(cwd, 2, args))
    require(exact(process.stdout, 16) == frame(128, 2), "missing next acceptance")
    answered = 0
    while True:
        header = exact(process.stdout, 16)
        if header == HEADER.pack(16, 1, 129, 2):
            require(exact(process.stdout, 16) == bytes(16), "late control changed second result")
            break
        require(header == ping and answered < 6, "missing new heartbeat")
        current = exact(process.stdout, 8)
        number, = struct.unpack("<Q", current)
        require(number > sequence, "old heartbeat reused")
        sequence = number
        if not answered:
            write_frame(process.stdin, frame(4, 0, retired) + frame(2, 1))
        write_frame(process.stdin, frame(4, 0, current))
        answered += 1
    require(answered > 0, "new job lost heartbeat")
    write_frame(process.stdin, frame(2, 2) + frame(5, 0))
    counts = frame(131, 0, struct.pack("<6Q", 2, 2, 2, 0, 0, 0))
    require(exact(process.stdout, len(counts)) == counts, "late cancellation changed counters")
    write_frame(process.stdin, frame(3, 0))
    require(process.wait(timeout=10) == 0, "late controls broke shutdown")


def adverse(service, tools, cwd, log):
    # Invalid framing must never start an application or await a claimed body.
    observations = {}
    invalid = {
        "invalid-version": HEADER.pack(0, 99, 1, 1),
        "oversized": HEADER.pack((16 << 20) + 1, 1, 1, 1),
        "zero-id": frame(1, 0),
        "partial-header": frame(1, 1)[:15],
        "partial-body": HEADER.pack(8, 1, 1, 1) + b"x",
    }
    for label, data in invalid.items():
        with raw(service, tools, cwd, log) as process:
            write_frame(process.stdin, data)
            if label.startswith("partial-"):
                process.stdin.close()
            observations[label] = process.wait(timeout=10)
            require(observations[label] == 3, label)
            os.set_blocking(process.stdout.fileno(), False)
            require(process.stdout.read(1) == b"", "unexpected terminal on malformed frame")

    with raw(service, tools, cwd, log) as process:
        # Split a non-UTF-8 word across writes. Its framing is valid.
        request = submission(cwd, 9, [b"\xff"])
        for part in (request[:1], request[1:15], request[15:]):
            write_frame(process.stdin, part)
        refusal = frame(129, 9, struct.pack("<II", 2, 3))
        require(exact(process.stdout, len(refusal)) == refusal, "expected encoding refusal")
        write_frame(process.stdin, frame(5, 0))
        counters = frame(131, 0, struct.pack("<6Q", 1, 0, 1, 0, 0, 1))
        require(exact(process.stdout, len(counters)) == counters, "prelaunch counter mismatch")
        write_frame(process.stdin, request)
        observations["reused-id"] = process.wait(timeout=10)
        require(observations["reused-id"] == 3, "accepted a reused ID")

    with raw(service, tools, cwd, log) as process:
        process.stdin.close()
        observations["idle-eof"] = process.wait(timeout=10)
        require(observations["idle-eof"] == 0, "idle EOF")

    words = [os.fsencode(arg) for arg in FIXTURE_ARGS]
    with raw(service, tools, cwd, log) as process:
        late_controls(process, cwd, words)
        observations["late-controls"] = process.returncode

    for label, code in (("active-stop", 0), ("active-eof", 4), ("no-ack", 4),
                        ("closed-reader", 4), ("stalled-reader", 4)):
        print("transport", label, flush=True)
        with raw(service, tools, cwd, log) as process:
            args = [b"block"] if label == "stalled-reader" else [b"sleep", label.encode()]
            write_frame(process.stdin, submission(cwd, 1, words + args))
            require(exact(process.stdout, 16) == frame(128, 1), "missing acceptance")
            if label != "stalled-reader":
                deadline = time.monotonic() + 5
                while not (cwd / label).is_file() or not (cwd / label).stat().st_size:
                    require(time.monotonic() < deadline, "child did not start")
                    time.sleep(0.02)
            if label == "active-stop":
                write_frame(process.stdin, frame(3, 0))
            elif label == "active-eof":
                process.stdin.close()
            elif label == "closed-reader":
                process.stdout.close()
            elif label == "no-ack":
                require(exact(process.stdout, 16) == HEADER.pack(8, 1, 130, 0), "missing ping")
                require(struct.unpack("<Q", exact(process.stdout, 8))[0] > 0, "zero ping")
            # Keep the request pipe open on read failure. In the stall case,
            # withhold all reads so the pending terminal exceeds pipe capacity.
            observations[label] = process.wait(timeout=25)
            require(observations[label] == code, f"{label}: exit {observations[label]}")
            if label != "stalled-reader":
                pid = int((cwd / label).read_text())
                try:
                    os.kill(pid, 0)
                except ProcessLookupError:
                    continue
                raise RuntimeError(f"{label}: child still present")
    return observations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--service", type=Path, required=True)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--lock", type=Path, required=True)
    options = parser.parse_args()
    require(platform.system() == "Darwin" and platform.machine() == "arm64", "use the M4 build worker")
    service = options.service.resolve(strict=True)
    tools = options.bin.resolve(strict=True)
    os.umask(0o077)
    with forge.reservation(options.lock.absolute()):
        out = forge.fresh(options.out, tools, service.parent)
        real = out / "compiler"
        fixtures = out / "fixtures"
        working = out / "working"
        for directory in (real, fixtures, working):
            directory.mkdir()
        # A private mock tool installation. The real installation stays intact.
        (fixtures / "clang").symlink_to(Path(sys.executable).resolve(strict=True))
        (fixtures / "clang++").symlink_to(service)
        (fixtures / "llc").symlink_to("/usr/bin/env")
        images = dict(service=forge.digest(service), compiler=forge.digest(tools / "clang-23"))
        require(images["service"] != images["compiler"], "unexpected service identity")
        report = dict(images=images, client=forge.digest(ROOT / "portman/client/__init__.py"),
                      oracle=forge.digest(Path(__file__)), fixture=forge.digest(CHILD))
        log = out / "service.log"
        with log.open("xb") as stream:
            report["compiler"] = asyncio.run(compare_tools(service, tools, real, stream))
            report["fixtures"] = asyncio.run(processes(service, fixtures, working, stream))
            report["transport"] = adverse(service, fixtures, working, stream)
        require(images == dict(service=forge.digest(service), compiler=forge.digest(tools / "clang-23")),
                "changed installation")
        with log.open("rb") as data:
            for line in data:
                require(not any(pattern in line for pattern in
                                [b"Sanitizer", b"runtime error:", b"PORTMAN_ONLY", b"PORTMAN_MARK"]),
                        "sanitizer finding or private data in service log")
        report["passed"] = True
        forge.publish(out / "service.json", report)
        print(json.dumps(report, sort_keys=True))


if __name__ == "__main__":
    main()
