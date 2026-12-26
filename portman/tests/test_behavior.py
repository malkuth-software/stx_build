# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Exercise the behavior judge without executing a compiler or any fixture."""
from dataclasses import replace
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import behavior as b


class Behavior(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.out = self.root / "trial"
        self.out.mkdir()
        self.stock = self.install("stock", b"one")
        self.candidate = self.install("candidate", b"two")

    def install(self, name, data):
        prefix = self.root / name
        resource = prefix / "lib/clang/23/include"
        resource.mkdir(parents=True)
        (resource / "stddef.h").write_bytes(b"fixture")
        target = prefix / "bin/clang-23"
        target.parent.mkdir()
        target.write_bytes(data)
        target.chmod(0o755)
        for alias in b.ALIASES:
            target.with_name(alias).symlink_to(target.name)
        return target

    def test_driver_replacement_requires_distinct_content_and_equal_resources(self):
        self.candidate.write_bytes(b"one")
        with self.assertRaisesRegex(RuntimeError, "same compiler"):
            b.driver_pair(self.stock, self.candidate)
        self.candidate.write_bytes(b"two")
        resource = self.candidate.parents[1] / "lib/clang/23/include/stddef.h"
        resource.write_bytes(b"changed")
        with self.assertRaisesRegex(RuntimeError, "resource trees"):
            b.driver_pair(self.stock, self.candidate)

    def test_staging_uses_the_same_alias_and_different_inode(self):
        pair = b.driver_pair(self.stock, self.candidate)
        first = b.stage(self.out, pair["stock"]) / "clang"
        with first.open("rb") as before:
            second = b.stage(self.out, pair["portman"]) / "clang"
            self.assertEqual(first, second)
            self.assertEqual(before.read(), b"one")
            self.assertEqual(second.read_bytes(), b"two")
        second.with_name("clang-cl").unlink()
        second.with_name("clang-cl").symlink_to("clang")
        with self.assertRaisesRegex(RuntimeError, "alias"):
            b.stage(self.out, pair["portman"])

    def test_equal_failures_are_not_positive_evidence(self):
        wanted = b.Case("consumer", "clang", (), supplies=(("a.o", b"ok"),))
        failure = b.Observation(1, b"", b"error: unknown argument", {})
        self.assertEqual(b.differences(failure, failure), [])
        self.assertCountEqual(b.validate(wanted, failure),
                              ["exit", "artifact-set", "unsupported", "error-count"])
        bad = b.Observation(0, b"", b"", {"a.o": (0o600, b"")})
        self.assertEqual(b.validate(wanted, bad), ["artifact-content"])
        self.assertEqual(b.validate(wanted, replace(bad, outputs={})), ["artifact-set"])

    def test_negative_cases_require_the_expected_diagnostic(self):
        case = b.Case("negative", "clang", (), exit=1, errors=1, stderr=(b"unknown type",))
        wrong = b.Observation(1, b"", b"error: unknown argument", {})
        self.assertIn("stderr-content", b.validate(case, wrong))
        good = replace(wrong, stderr=b"x:1: error: unknown type\n")
        self.assertFalse(b.validate(case, good))
        self.assertIn("exit", b.validate(case, replace(good, status=-6)))

    def test_bytewise_differences_do_not_normalize_paths_or_mode(self):
        original = b.Observation(0, b"\x00\n", b"first/f.cc\n", {"a.o": (0o600, b"abc")})
        altered = b.Observation(1, b"\x00\r\n", b"second/f.cc\n",
                                {"a.o": (0o700, b"abd"), "extra": (0o600, b"x")})
        self.assertCountEqual(b.differences(original, altered),
                              ["exit", "stdout", "stderr", "artifact-bytes", "artifact-mode", "artifact-set"])

    def test_input_lifetime(self):
        with self.assertRaisesRegex(RuntimeError, "removed"):
            b.inventory(self.out, {"input": b"old"})
        file = self.out / "input"
        file.write_bytes(b"new")
        with self.assertRaisesRegex(RuntimeError, "modified"):
            b.inventory(self.out, {"input": b"old"})
        (self.out / "out").symlink_to(self.candidate)
        with self.assertRaisesRegex(RuntimeError, "invalid artifact"):
            b.inventory(self.out, {"input": b"new"})

    def test_fixtures_cover_all_aliases_and_physical_cuts(self):
        suite = b.cases()
        names = {case.name for case in suite}
        self.assertTrue({"module", "pch"}.issubset(names))
        self.assertEqual(len(names), len(suite))
        self.assertEqual(set(b.ALIASES + b.EXTRA), {case.tool for case in suite})
        self.assertIn("std=c++20", " ".join(b.CPP))
        for case in suite:
            if case.name.startswith("physical-"):
                cut = int(case.name.partition("-")[2])
                self.assertEqual(b.mixed(cut)[cut:cut + 2], b"\r\n")
            if case.exit:
                self.assertTrue(case.stderr)
            else:
                self.assertTrue(case.stdout or case.stderr or case.supplies)

    def test_cross_matrix_and_sanitized_report(self):
        pair = b.driver_pair(self.stock, self.candidate)
        reads = []

        def fixture(root, executable, case, label):
            if case.name.startswith("read-"):
                reads.append(label)
            if case.name in ("native-c", "alias-c"):
                marker = b"\x7fELF"
            else:
                marker = None
            outputs = {name: (0o600, marker or data) for name, data in case.supplies}
            stderr = b" ".join(case.stderr)
            stderr += b"warning: " * (case.warnings or 0)
            stderr += b"error: " * max(0, (case.errors or case.exit) - stderr.count(b"error: "))
            return b.Observation(case.exit, b" ".join(case.stdout), stderr, outputs)

        with patch.object(b, "invoke", fixture):
            result = b.check(self.out, pair)
        self.assertEqual(result["failures"], {})
        self.assertTrue(result["passed"])
        expected = {f"{reader}-reads-{writer}-{kind}" for kind, artifact in b.CROSS
                    for reader in b.SIDES for writer in b.SIDES}
        self.assertCountEqual(reads, expected)
        self.assertEqual(result["cross_reads"], 8)
        self.assertNotIn(str(self.root), json.dumps(result))


if __name__ == "__main__":
    unittest.main()
