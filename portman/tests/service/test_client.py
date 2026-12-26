# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Python-only tests. Use verify.py separately on a build worker."""
import asyncio
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from portman.client import (Counters, ProtocolError, Session, SUBMIT_LIMIT, Tag, WORD_LIMIT,
                            _submission, _terminal)

PEER = Path(__file__).with_name("peer.py").resolve()


class Frames(unittest.IsolatedAsyncioTestCase):
    def test_admission(self):
        for word in ("\x00", "a" * (WORD_LIMIT + 1), "\udcff"):
            with self.assertRaises(ValueError):
                _submission("clang", [word], "/w", (), b"", 8)
        for bad in (["=value"], ["NOVALUE"], ["A=\x00"]):
            with self.assertRaises(ValueError):
                _submission("clang", [], "/w", bad, b"", 8)
        for count in (0, 3600001, -1):
            with self.assertRaises(ValueError):
                _submission("clang", [], "/w", None, b"", count)
        with self.assertRaises(ValueError):
            _submission("clang", [""] * 16385, "/w", None, b"", 8)
        with self.assertRaises(ValueError):
            _submission("clang", [], "relative", None, b"", 8)
        with self.assertRaises(ValueError):
            _submission("other", [], "/w", None, b"", 8)
        with self.assertRaises(ValueError):
            _submission("clang", [], "/w", None, bytes(SUBMIT_LIMIT), 8)

    def test_counts(self):
        self.assertEqual(_submission("clang", [], "/w", (), b"", 9).hex(),
                         "00000000090000000000000000000000020000002f7700000000")
        self.assertEqual(_submission("clang", [], "/w", None, b"", 9)[12:16], b"\xff" * 4)

    async def test_bounds_before_read(self):
        for length, data in [(2**32 - 1, b""), (16, bytes(8) + b"\xff" * 4),
                             (17, bytes(16)), (8, b"\x03" + bytes(7)),
                             (16, bytes(8) + b"\x01\0\0\0")]:
            reader = asyncio.StreamReader()
            reader.feed_data(data)
            async with asyncio.timeout(1):
                with self.assertRaises(ProtocolError):
                    await _terminal(reader, 1, length, True)


@unittest.skipUnless(os.name == "posix", "requires an executable script interpreter line")
class Peer(unittest.IsolatedAsyncioTestCase):
    async def test_single_session(self):
        async with Session(PEER, ROOT) as service:
            pid = service.pid
            self.assertEqual(await service.counters(), Counters(0, 0, 0, 0, 0, 0))
            with self.assertRaises(ValueError):
                await service.run("clang", ["\0"])
            result = await service.run("clang3++", ["fixture", "", "a b", "λ"],
                                       env=["A=first", "A=second"], stdin=b"\x00s\xff")
            self.assertEqual((result.job, result.code, result.stdout, result.stderr), (1, 0, b"\0\xff", b"!"))
            self.assertEqual((await service.run("clang", ["exit"])).code, 7)
            flag = asyncio.Event()
            flag.set()
            self.assertEqual((await service.run("clang", ["cancel"], cancel=flag)).tag, Tag.CANCELLED)
            self.assertEqual((await service.run("clang", ["refuse"])).tag, Tag.REFUSED)
            self.assertEqual((await service.run("llc", [])).job, 5)
            self.assertEqual(service.pid, pid)
            self.assertEqual((await service.counters()).submissions, 5)
        with self.assertRaises(RuntimeError):
            await service.run("clang", [])

    async def test_fatal(self):
        for name in ("invalid-id", "unaccepted", "double", "too-large", "bad-count",
                     "cut", "no-result", "heartbeat-zero", "replay"):
            with self.subTest(name=name):
                async with asyncio.timeout(8):
                    async with Session(PEER, ROOT) as service:
                        with self.assertRaises((ProtocolError, EOFError)):
                            await service.run("clang", [name], timeout_ms=1000)
                        with self.assertRaises(RuntimeError):
                            await service.run("clang", [])

    async def test_duplicate(self):
        with self.assertRaises(ProtocolError):
            async with Session(PEER, ROOT) as service:
                await service.run("clang", ["duplicate"])

    def test_batch(self):
        with tempfile.TemporaryDirectory() as tmp:
            jobs = Path(tmp) / "jobs.jsonl"
            jobs.write_text("\n".join(json.dumps(job) for job in
                                        [["clang3", "-std=c17"], ["clang++", "exit"], ["llc"]]))
            cmd = [sys.executable, "-B", "-m", "portman.client", "--service", PEER, "--bin", ROOT,
                   "--jobs", jobs]
            run = subprocess.run(cmd, cwd=ROOT, timeout=10, capture_output=True)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (7, b"\0\xff" * 2, b"!!"))


if __name__ == "__main__":
    unittest.main()
