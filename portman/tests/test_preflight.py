# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Exercise the actual preflight command in disposable Git repositories."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "preflight.py"
HARNESS = Path(os.environ.get("PORTMAN_HARNESS", ROOT.parent / "template_harness" / "harness")).resolve()


class Preflight(unittest.TestCase):
    def setUp(self) -> None:
        scope = tempfile.TemporaryDirectory()
        self.addCleanup(scope.cleanup)
        self.root = Path(scope.name)
        self.env = dict(os.environ, PORTMAN_HARNESS=str(HARNESS))
        self.git("init", "-q")
        self.git("config", "user.name", "Preflight")
        self.git("config", "user.email", "preflight@example.invalid")
        (self.root / "tools").mkdir()
        shutil.copyfile(SCRIPT, self.root / "tools" / "preflight.py")
        self.write("old.cpp", "int old;\n")
        self.write("legacy.cpp", "auto outside = 1;\n")
        self.write(".gitignore", "ignored.cpp\n")
        self.git("add", ".")
        self.git("commit", "-qm", "Initial files")

    def git(self, *args: str) -> None:
        subprocess.run(["git", *args], cwd=self.root, check=True)

    def write(self, name: str, source: str) -> None:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(source, encoding="utf-8")

    def run_gate(self, *args: str, fails: bool = False) -> str:
        result = subprocess.run([sys.executable, "tools/preflight.py", *args], cwd=self.root, env=self.env,
                                capture_output=True, text=True)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, int(fails), output)
        return output

    def test_untracked_and_ignored(self) -> None:
        self.write("ignored.cpp", "auto ignored = 1;\n")
        self.run_gate()
        for ext in ("h", "hh", "hpp", "c", "cc", "cxx", "cpp", "m", "mm", "inc", "inl"):
            self.write("portman/space ü." + ext, "auto forbidden = 1;\n")
        output = self.run_gate(fails=True)
        self.assertEqual(output.count("explicit-type"), 11)
        self.assertNotIn("ignored.cpp", output)

    def test_staged_content_hidden_by_edit_or_deletion(self) -> None:
        self.write("old.cpp", "auto forbidden = 1;\n")
        self.git("add", "old.cpp")
        self.write("old.cpp", "int old;\n")
        self.assertIn("index:old.cpp:1: explicit-type", self.run_gate(fails=True))
        (self.root / "old.cpp").unlink()
        self.assertIn("index:old.cpp:1: explicit-type", self.run_gate(fails=True))
        self.git("add", "-u")
        self.run_gate()

    def test_module_and_fragment_checks_on_files_and_overlays(self) -> None:
        suffixes = ("ccm", "cppm", "CXXM", "c++m", "ixx", "mpp", "iim", "iih", "cp",
                    "c++", "h++", "hxx", "inl", "ipp", "tcc", "tpp", "txx")
        source = ("auto forbidden = 1;\n"
                  "const Entry &item(const TablesSnapshot &source);\n"
                  "EntryFn entry = reinterpret_cast<EntryFn>(dlsym(lib, name));\n")
        body = "".join("+" + line for line in source.splitlines(keepends=True))
        for ext in suffixes:
            self.write("portman/direct." + ext, source)
            self.write(f"portman/{ext}.patch", f"--- /dev/null\n+++ b/new.{ext}\n@@ -0,0 +1,3 @@\n{body}")
        output = self.run_gate("--all", fails=True)
        for ext in suffixes:
            with self.subTest(ext=ext):
                for line, rule in enumerate(("explicit-type", "borrow-refuses-temporaries",
                                             "foreign-type-from-declaration"), start=1):
                    self.assertIn(f"direct.{ext}:{line}: {rule}", output)
                    self.assertIn(f"{ext}.patch (b/new.{ext}):{line+3}: {rule}", output)

    def test_committed_and_whole_scope(self) -> None:
        self.write("portman/example.inc", "const int& first(const std::vector<int>& source);\n")
        self.git("add", "portman")
        self.git("commit", "-qm", "Change")
        self.run_gate()
        for args in (("--since", "HEAD~1"), ("--all",)):
            output = self.run_gate(*args, fails=True)
            self.assertIn("borrow-refuses-temporaries", output)
            self.assertNotIn("legacy.cpp", output)
        self.run_gate("--since", "missing-reference", fails=True)

    def test_python_syntax_without_execution(self) -> None:
        self.write("tool.py", "raise RuntimeError()\n")
        self.run_gate()
        self.write("tool.py", "if status\n")
        self.assertIn("tool.py", self.run_gate(fails=True))

    def test_untrusted_harness(self) -> None:
        self.env["PORTMAN_HARNESS"] = str(self.root)
        self.assertIn("check_house_style", self.run_gate(fails=True))
        self.write("check_house_style.py", "raise RuntimeError()\n")
        self.assertIn("does not match", self.run_gate(fails=True))
        shutil.copyfile(HARNESS / "check_house_style.py", self.root / "check_house_style.py")
        self.assertIn("check_lifetime_rules", self.run_gate(fails=True))

    def test_patch_additions_context_and_multiple_files(self) -> None:
        patch = (
            "An overlay\n\n--- a/old.cpp\n+++ b/old.cpp\n"
            "@@ -2,3 +2,5 @@ void f()\n"
            " auto old = x->value;\n"
            "-auto removed = 2;\n"
            "+const char *text = \"auto ->\";\n"
            " /* comment\n"
            "+auto ignored; */\n"
            "+// auto ignored\n"
            "@@ -20 +22 @@\n"
            "-auto old;\n"
            "+int retained;\n"
            "--- /dev/null\n+++ b/new.inc\n"
            "@@ -0,0 +1,2 @@\n"
            "+int new_value = 0;\n"
            "+++new_value;\n"
            "\\ No newline at end of file\n"
        )
        self.write("trial.patch", patch)
        self.run_gate()
        self.write("trial.patch", patch.replace("+++new_value;", "+++counter; auto bad = 1;"))
        output = self.run_gate(fails=True)
        self.assertIn("trial.patch (b/new.inc):19: explicit-type", output)
        self.assertEqual(output.count("explicit-type"), 1)

    def test_patch_lifetime_rules_and_arrows(self) -> None:
        self.write("headers.diff", "--- a/a.hpp\n+++ b/a.hpp\n@@ -2,2 +2,4 @@\n"
                                  " auto unchanged = p->x;\n"
                                  " int keep;\n"
                                  "+const Entry &item(const TablesSnapshot &source);\n"
                                  "+int n = p->size;\n")
        output = self.run_gate(fails=True)
        self.assertIn("borrow-refuses-temporaries", output)
        self.assertIn("arrow-or-trailing-return", output)
        self.assertNotIn("explicit-type", output)

    def test_bad_diff_cannot_pass_as_empty(self) -> None:
        for text in ("", "word\n", "--- a/a.c\n+++ b/a.c\n@@ -1 +1,2 @@\n-int x;\n+int y;\n",
                     "--- a/a.c\n+++ b/a.c\n@@ -1 +1 @@\n-int x;\n+int y;\n+auto z;\n"):
            with self.subTest(text=text):
                self.write("bad.diff", text)
                self.run_gate(fails=True)


if __name__ == "__main__":
    unittest.main()
