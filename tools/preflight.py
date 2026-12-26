#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Check staged, unstaged and untracked source, including C++ inside unified diffs.

    python3 tools/preflight.py                 # changes against HEAD
    python3 tools/preflight.py --since REV     # include commits since REV
    python3 tools/preflight.py --all           # whole Portman scope

Set PORTMAN_HARNESS to the harness/ directory of malkuth-software/template_harness
at b2c2c01a8a2e8773b6090a202583c20888c29ab4. The default is the adjacent
template_harness/harness. Both checkers must match that revision.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from types import ModuleType

ROOT = Path(__file__).resolve().parents[1]
PINS = {
    "check_house_style": "ebb86ef0a5030233b12d6f35e97cb21802b0655324544fb9d6510c0e6d29d9ed",
    "check_lifetime_rules": "7ad1c02acd80759b941aefc9bc67db29d7a1215e2d6b29f6c3c39c18ed715bef",
}
PATCHES = {".patch", ".diff"}
# Include Clang's module source and preprocessed module/header-unit spellings,
# and the alternative .ixx and .mpp names used by other build systems.
EXTRA_SOURCES = {
    ".c", ".c++", ".cp", ".h++", ".hxx", ".inl", ".ipp", ".tcc", ".tpp", ".txx",
    ".ccm", ".cppm", ".cxxm", ".c++m", ".ixx", ".mpp", ".iim", ".iih",
}
HUNK = re.compile(r"^@@ -\d+(?:,(\d+))? \+\d+(?:,(\d+))? @@")


def harness() -> tuple[ModuleType, ModuleType]:
    folder = Path(os.environ.get("PORTMAN_HARNESS", ROOT.parent / "template_harness" / "harness"))
    modules = []
    for name, digest in PINS.items():
        path = folder / (name + ".py")
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"{path} does not match the pinned template_harness revision")
        # Execute the verified bytes. The lifetime checker imports the spelling
        # checker by name. Neither a stale pyc nor a sibling module may replace it.
        module = ModuleType(name)
        sys.modules[name] = module
        exec(compile(data, str(path), "exec"), module.__dict__)
        modules.append(module)
    return modules[0], modules[1]


def git(*args: str, data: bytes | None = None) -> bytes:
    result = subprocess.run(["git", *args], cwd=ROOT, input=data, stdout=subprocess.PIPE, check=True)
    return result.stdout


def names(*args: str) -> set[Path]:
    return {Path(os.fsdecode(name)) for name in git(*args).split(b"\0") if name}


def selection(since: str, entire: bool) -> tuple[set[Path], set[Path]]:
    # If a staged edit is hidden by a later edit or deletion, also check the
    # staged bytes that git commit will actually use.
    unstaged = names("diff", "--no-renames", "--name-only", "-z", "--")
    if entire:
        tracked = names("ls-files", "-z", "--", "portman", "tools/preflight.py")
        deleted = names("ls-files", "-d", "-z", "--")
        return (tracked - deleted) | names("ls-files", "-oz", "--exclude-standard", "--", "portman"), tracked & unstaged
    base = git("rev-parse", "--verify", "--end-of-options", since + "^{commit}").decode().strip()
    options = ("--no-renames", "--name-only", "--diff-filter=d", "-z", base, "--")
    work = names("diff", *options) | names("ls-files", "-oz", "--exclude-standard")
    return work, names("diff", "--cached", *options) & unstaged


@dataclass
class Source:
    display: str
    name: str
    text: str
    # For an overlay, map postimage lines to additions in the patch. Context
    # participates in lexical masking but cannot raise a finding on its own.
    additions: dict[int, int] | None = None


def overlay(display: str, data: bytes, extensions: set[str]) -> list[Source]:
    # Git validates unified syntax and decodes quoted filenames. Never open a
    # path supplied by an overlay. Cross-check our hunk counts against Git.
    table = git("apply", "--numstat", "-p0", "-z", data=data)
    stats = [row.split(b"\t", 2) for row in table.split(b"\0") if row]
    lines = data.decode("utf-8-sig").split("\n")
    sources = []
    index = 0
    files = 0
    while index < len(lines):
        if not lines[index].startswith("--- ") or index + 1 >= len(lines) or not lines[index+1].startswith("+++ "):
            if lines[index].startswith(("@@ ", "+++ ")) or (files and lines[index].startswith("+")):
                raise ValueError(f"{display}:{index+1}: unclaimed diff line")
            index += 1
            continue
        if files >= len(stats):
            raise ValueError(f"{display}:{index+1}: unexpected file header")
        added, removed, raw_name = stats[files]
        name = os.fsdecode(raw_name)
        files += 1
        index += 2
        body = []
        additions = {}
        deletions = 0
        while index < len(lines):
            match = HUNK.match(lines[index])
            if match is None:
                break
            old, new = int(match[1] or "1"), int(match[2] or "1")
            index += 1
            if body:
                body.append(";")  # Disjoint hunks do not form one expression.
            while old or new:
                if index >= len(lines) or min(old, new) < 0:
                    raise ValueError(f"{display}:{index+1}: invalid hunk length")
                line = lines[index]
                index += 1
                if line.startswith("\\ No newline at end of file"):
                    continue
                if not line or line[0] not in " +-":
                    raise ValueError(f"{display}:{index}: expected a unified diff line")
                if line[0] != "+":
                    old -= 1
                if line[0] == "-":
                    deletions += 1
                else:
                    new -= 1
                    body.append(line[1:])
                    if line[0] == "+":
                        additions[len(body)] = index
            if index < len(lines) and lines[index].startswith("\\ No newline at end of file"):
                index += 1
        if not (additions or deletions) or (len(additions), deletions) != (int(added), int(removed)):
            raise ValueError(f"{display}: unsupported or incomplete patch for {name}")
        if additions and Path(name).suffix.lower() in extensions:
            sources.append(Source(f"{display} ({name})", Path(name).name, "\n".join(body), additions))
    if not files or files != len(stats):
        raise ValueError(f"{display}: expected a nonempty unified text diff")
    return sources


def check_sources(sources: list[Source], spelling: ModuleType, lifetime: ModuleType) -> int:
    findings = 0
    # inspect_paths collects deleted overloads from included headers by basename.
    # Preserve that relationship without trusting directory names from a diff.
    with tempfile.TemporaryDirectory() as directory:
        inputs = {}
        for index, source in enumerate(sources):
            path = Path(directory) / str(index) / source.name
            path.parent.mkdir()
            path.write_text(source.text, encoding="utf-8")
            inputs[path] = source
            for item in spelling.inspect(source.text):
                line = source.additions.get(item.line) if source.additions is not None else item.line
                if line is not None:
                    print(f"{source.display}:{line}: {item.rule}")
                    findings += 1
        # Pass the explicit files. The harness's directory walker would skip
        # module units and other suffixes outside its default set.
        for item in lifetime.inspect_paths(list(inputs)):
            source = inputs[Path(item.path)]
            line = source.additions.get(item.line) if source.additions is not None else item.line
            if line is not None:
                print(f"{source.display}:{line}: {item.rule}: {item.detail}")
                findings += 1
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--since", default="HEAD")
    scope.add_argument("--all", action="store_true")
    args = parser.parse_args()
    spelling, lifetime = harness()
    extensions = set(spelling.EXTENSIONS) | EXTRA_SOURCES
    selected = extensions | PATCHES | {".py"}
    findings = 0
    count = 0
    for staged, paths in enumerate(selection(args.since, args.all)):
        sources = []
        for path in sorted(paths):
            suffix = path.suffix.lower()
            if suffix not in selected:
                continue
            display = ("index:" if staged else "") + str(path)
            if not staged and (ROOT / path).is_symlink():
                raise ValueError(f"{path}: expected a regular file")
            data = git("show", ":" + str(path)) if staged else (ROOT / path).read_bytes()
            if suffix in PATCHES:
                sources.extend(overlay(display, data, extensions))
            elif suffix == ".py":
                compile(data, display, "exec")
            else:
                sources.append(Source(display, path.name, data.decode("utf-8-sig")))
            count += 1
        if sources:
            findings += check_sources(sources, spelling, lifetime)
    print(f"preflight: {count} source or patch files, {findings} findings")
    return int(findings != 0)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, SyntaxError, subprocess.CalledProcessError) as error:
        print(f"preflight: {error}", file=sys.stderr)
        sys.exit(1)
