#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Compare two actual Clang 23.1.7 installations on a trusted worker.

python3 -B portman/behavior.py --control A/tree/bin/clang-23 \
    --candidate B/tree/bin/clang-23 --out FRESH --lock LOCK

Keep the private directory and staging prefix off public servers. Only
behavior.json is a public record. An interrupted run has no final record.
"""
from __future__ import annotations

import argparse
import hashlib
from dataclasses import dataclass, replace
import json
import os
from pathlib import Path
import stat
import subprocess
import sys

import forge
from forge import require
from judge import check_driver, driver_identity, install_driver

FIXTURES = Path(__file__).resolve().parent / "tests" / "behavior"
EPOCH = 1767225600
LIMIT = 16 * 1024 * 1024
ALIASES = ("clang", "clang++", "clang-cl", "clang-cpp")
EXTRA = ("clang3", "clang3++")
ARM = "--target=arm64-apple-macos14"
X86 = "--target=x86_64-unknown-linux-gnu"
CPP = (ARM, "-std=c++20", "-O2", "-nostdinc")
PREFIX = ("-include", "record.hpp", "consumer.cpp")
CROSS = (("pch", "record.pch"), ("module", "portman.pcm"))
SIDES = ("stock", "portman")


@dataclass(frozen=True)
class Case:
    name: str
    tool: str
    args: tuple[str, ...]
    files: tuple[tuple[str, bytes], ...] = ()
    supplies: tuple[tuple[str, bytes], ...] = ()
    stdin: bytes = b""
    exit: int = 0
    stdout: tuple[bytes, ...] = ()
    stderr: tuple[bytes, ...] = ()
    warnings: int | None = 0
    errors: int | None = 0


@dataclass(frozen=True)
class Observation:
    status: int
    stdout: bytes
    stderr: bytes
    outputs: dict[str, tuple[int, bytes]]


def mixed(cut: int) -> bytes:
    # Place CR at a chosen absolute offset. The fourth physical terminator
    # is LF followed by a separate CR, which counts as another line.
    return b"//" + b"x" * (cut - 2) + b"\r\n//two\r//three\n//four\n\r#error mixed_boundary\n"


def transitions() -> tuple[tuple[str, bytes], ...]:
    files = []
    includes = []
    levels = ("ignored", "warning", "error")
    for i in range(60):
        name = f"branch{i}.hpp"
        content = (f'#pragma clang diagnostic push\n'
                   f'#pragma clang diagnostic {levels[i % 3]} "-Wunused-variable"\n'
                   f'#line {300 + i} "logical{i}.hpp"\n'
                   f'inline void site{i}() {{ DECLARE(); }}\n'
                   f'#pragma clang diagnostic pop\n')
        files.append((name, content.encode()))
        includes.append(f'#include "{name}"\n')
    source = "#define DECLARE() unsigned unused = 1U\n" + "".join(includes)
    files.append(("branches.cpp", source.encode()))
    return tuple(files)


def cases() -> list[Case]:
    result = [
        Case("version", "clang", ("--version",), stdout=(b"clang version 23.1.7",)),
        Case("driver-plan", "clang++", (*CPP, "-###", "-c", *PREFIX, "-o", "plan.o"),
             stderr=(b"-cc1", b"consumer.cpp", b"plan.o")),
        Case("preprocess", "clang-cpp", ("-P", "-x", "c", "words.c"),
             stdout=(b"accumulate_samples", b"1664525U")),
        Case("cl-alias", "clang-cl", ("--target=x86_64-pc-windows-msvc", "/nologo", "/X", "/Brepro",
                                     "/TC", "/c", "words.c", "/Fowords.obj"),
             supplies=(("words.obj", b"\x64\x86"),), warnings=None),
        Case("cc1", "clang", ("-cc1", "-triple", "x86_64-unknown-linux-gnu", "-std=c17",
                                "-emit-llvm", "-o", "-", "-x", "c", "words.c"),
             stdout=(b"target triple", b"@accumulate_samples(")),
        Case("cc1as", "clang", ("-cc1as", "-triple", "aarch64-unknown-linux-gnu",
                                 "-filetype", "obj", "-o", "one.o", "one.s"),
             files=(("one.s", b".text\n.globl twice\ntwice:\n  add w0, w0, w0\n  ret\n"),),
             supplies=(("one.o", b"\x7fELF"),)),
        Case("binary-stdout", "clang", (X86, "-std=c11", "-c", "words.c", "-o", "-"),
             stdout=(b"\x7fELF", b"accumulate_samples")),
        Case("stdin", "clang3", (X86, "-std=c17", "-O2", "-S", "-o", "-", "-x", "c", "-"),
             stdin=b"unsigned square(unsigned x) { return x * x; }\n", stdout=(b"square",)),
        Case("resource", "clang", (ARM, "-nostdlibinc", "-ffreestanding", "-E", "-P", "-x", "c", "-"),
             stdin=b"#include <stddef.h>\nsize_t resource_size;\n", stdout=(b"size_t resource_size",)),
        Case("dependencies", "clang3++", (*CPP, "-MD", "-MF", "unit.d", "-MT", "unit.o",
                                        "-c", *PREFIX, "-o", "unit.o"),
             supplies=(("unit.o", b"\xcf\xfa\xed\xfe"), ("unit.d", b"record.hpp"))),
        Case("response", "clang++", ("@outer.rsp",),
             files=(("outer.rsp", b'@flags.rsp -c -include record.hpp consumer.cpp -o "nested result.o"\n'),
                    ("flags.rsp", b"--target=arm64-apple-macos14 -std=c++20 -nostdinc -O2\n")),
             supplies=(("nested result.o", b"\xcf\xfa\xed\xfe"),)),
        Case("warning-transitions", "clang++", (*CPP, "-Wunused-variable", "-fsyntax-only",
                                                "-ferror-limit=0", "branches.cpp"),
             files=transitions(), exit=1, warnings=20, errors=20,
             stderr=(b"logical1.hpp:301:", b"logical59.hpp:359:", b"expanded from macro 'DECLARE'")),
        Case("fixit", "clang++", (*CPP, "-fsyntax-only", "-fdiagnostics-parseable-fixits", "missing.cpp"),
             files=(("missing.cpp", b"struct Missing { unsigned value; }\n"),),
             exit=1, errors=1, stderr=(b"missing.cpp:1:", b"expected ';'", b"fix-it:")),
        Case("invalid-byte", "clang", ("-std=c17", "-fsyntax-only", "utf8.c"),
             files=(("utf8.c", b"unsigned \xffbad;\n"),),
             exit=1, errors=None, stderr=(b"utf8.c:1:", b"valid UTF-8")),
        Case("unicode-splices", "clang++", (*CPP, "-c", "names.cpp", "-o", "names.o"),
             files=(("names.cpp", b"constexpr unsigned a_\\u03B1 = 4U;\n"
                     b"static_assert(a_\xce\xb1 == 4U);\n"
                     b"unsigned prefix_of_123456789012345678901234567890\\\ncontinues() { return a_\xce\xb1; }\n"),),
             supplies=(("names.o", b"\xcf\xfa\xed\xfe"),)),
        Case("embedded-nul", "clang", ("-std=c17", "-fsyntax-only", "nul.c"),
             files=(("nul.c", b"int x;\x00int y;\n"),), warnings=1, stderr=(b"nul.c:1:", b"null character")),
        Case("failed-dependency", "clang++", (*CPP, "-c", "lost.cpp", "-o", "lost.o"),
             files=(("lost.cpp", b'#include "portman_absent.hpp"\n'),),
             exit=1, errors=1, stderr=(b"portman_absent.hpp", b"file not found")),
        Case("pch", "clang++", (*CPP, "-Xclang", "-fno-pch-timestamp", "-x", "c++-header",
                                "record.hpp", "-o", "record.pch"),
             supplies=(("record.pch", b"CPCH"),)),
        Case("module", "clang++", (*CPP, "-Xclang", "-fno-pch-timestamp", "--precompile",
                                   "portman.cppm", "-o", "portman.pcm"),
             supplies=(("portman.pcm", b"CPCH"),)),
    ]
    for cut in (15, 16, 17, 63, 64, 65, 127, 128, 129):
        result.append(Case(f"physical-{cut}", "clang", ("-fsyntax-only", "mixed.c"),
                           files=(("mixed.c", mixed(cut)),), exit=1, errors=1,
                           stderr=(b"mixed.c:6:", b"mixed_boundary")))
    for arch, target in (("arm", ARM), ("x86", X86)):
        for level in ("-O0", "-O2", "-O3", "-Oz"):
            result.append(Case(arch + level, "clang++",
                               (target, "-nostdinc", "-std=c++20", level, "-g", "-c", *PREFIX,
                                "-o", "main.o"), supplies=(("main.o", b"measured_weight"),)))
        result.append(Case(arch + "-sanitizers", "clang",
                           (target, "-std=c11", "-fsanitize=address,undefined", "-O1",
                            "-c", "words.c", "-o", "sanitize.o"),
                           supplies=(("sanitize.o", b"__asan"),)))
        result.append(Case(arch + "-bitcode", "clang++",
                           (target, "-std=c++20", "-nostdinc", "-O3", "-emit-llvm", "-c",
                            *PREFIX, "-o", "unit.bc"), supplies=(("unit.bc", b"BC\xc0\xde"),)))
    return result


def reader(kind: str, artifact: str, data: bytes) -> Case:
    args = ("-include-pch", artifact, "consumer.cpp") if kind == "pch" else (
        "-fmodule-file=portman=" + artifact, "import.cpp")
    return Case("read-" + kind, "clang++", (*CPP, "-c", *args, "-o", "read.o"),
                files=((artifact, data),), supplies=(("read.o", b"\xcf\xfa\xed\xfe"),))


def raw_cases() -> list[Case]:
    # Exercise the original installations and their own bin/lib relationship.
    # Select calls with location-independent contracts and retain every byte.
    return [
        Case("native-c", "clang", (X86, "-O2", "-c", "words.c", "-o", "words.o"),
             supplies=(("words.o", b"\x7fELF"),)),
        Case("native-cxx", "clang++", (*CPP, "-c", *PREFIX, "-o", "native.o"),
             supplies=(("native.o", b"\xcf\xfa\xed\xfe"),)),
        Case("native-rejection", "clang", (ARM, "-x", "c", "-fsyntax-only", "-"),
             stdin=b"#error requested_rejection\n", exit=1, errors=1,
             stderr=(b"error: requested_rejection",)),
    ]


def driver_pair(control: Path, candidate: Path) -> dict:
    drivers = {"stock": driver_identity(control), "portman": driver_identity(candidate)}
    left, right = drivers.values()
    require(left["sha256"] != right["sha256"], "same compiler on both sides")
    require(left["resources"] == right["resources"], "different resource trees")
    for entry in drivers.values():
        path = Path(entry["path"])
        for alias in ALIASES:
            require(path.samefile(path.with_name(alias)), f"missing or foreign alias: {alias}")
    return drivers


def stage(root: Path, entry: dict) -> Path:
    target = install_driver(root, entry)
    for alias in ALIASES[2:] + EXTRA:
        location = target / alias
        if not os.path.lexists(location):
            location.symlink_to("clang-23")
        require(os.readlink(location) == "clang-23", "bad staged alias")
    return target


def validate(case: Case, observed: Observation) -> list[str]:
    """Check each result independently. Shared errors cannot establish parity."""
    errors = []
    if observed.status != case.exit:
        errors.append("exit")
    if any(word not in observed.stdout for word in case.stdout):
        errors.append("stdout-content")
    if any(word not in observed.stderr for word in case.stderr):
        errors.append("stderr-content")
    if not case.stdout and observed.stdout:
        errors.append("unexpected-stdout")
    if case.warnings is not None and observed.stderr.count(b"warning: ") != case.warnings:
        errors.append("warning-count")
    # A fatal diagnostic contains the same 'error: ' suffix.
    if case.errors is not None and observed.stderr.count(b"error: ") != case.errors:
        errors.append("error-count")
    if case.exit != 0 and b"error: " not in observed.stderr:
        errors.append("missing-diagnostic")
    if any(flag in observed.stderr for flag in (
            b"unknown argument", b"unknown warning option", b"unsupported option",
            b"argument unused during compilation", b"unknown target triple")):
        errors.append("unsupported")
    if set(observed.outputs) != set(dict(case.supplies)):
        errors.append("artifact-set")
    for name, marker in case.supplies:
        if name in observed.outputs:
            data = observed.outputs[name][1]
            if not data or marker not in data:
                errors.append("artifact-content")
    return errors


def differences(left: Observation, right: Observation) -> list[str]:
    issues = []
    if left.status != right.status:
        issues.append("exit")
    if left.stdout != right.stdout:
        issues.append("stdout")
    if left.stderr != right.stderr:
        issues.append("stderr")
    if left.outputs.keys() != right.outputs.keys():
        issues.append("artifact-set")
    for name in left.outputs.keys() & right.outputs.keys():
        left_mode, left_bytes = left.outputs[name]
        right_mode, right_bytes = right.outputs[name]
        if left_mode != right_mode:
            issues.append("artifact-mode")
        if left_bytes != right_bytes:
            issues.append("artifact-bytes")
    return issues


def read_bounded(path: Path) -> bytes:
    info = path.lstat()
    require(stat.S_ISREG(info.st_mode) and info.st_size <= LIMIT, "invalid artifact")
    return path.read_bytes()


def inventory(cwd: Path, inputs: dict[str, bytes]) -> dict[str, tuple[int, bytes]]:
    outputs = {}
    for path in sorted(cwd.iterdir()):
        data = read_bounded(path)
        if path.name in inputs:
            require(data == inputs[path.name], "fixture modified")
        else:
            outputs[path.name] = (stat.S_IMODE(path.stat().st_mode), data)
    require(all((cwd / name).is_file() for name in inputs), "fixture removed")
    return outputs


def invoke(root: Path, binary: Path, case: Case, label: str) -> Observation:
    """Consume only the checked-in fixtures and outputs from this same run."""
    cwd = root / "work"
    cwd.mkdir()
    record = root / "private" / label
    record.mkdir()
    files = {path.name: read_bounded(path) for path in FIXTURES.iterdir() if not path.name.startswith(".")}
    for name, content in case.files:
        require(name not in files and name == Path(name).name, "bad fixture name")
        files[name] = content
    for name, content in files.items():
        path = cwd / name
        path.write_bytes(content)
        os.utime(path, (EPOCH, EPOCH))
    # Disable caller configuration, header search variables and ccache.
    # Exclude user SDK and library directories. These calls perform no linking.
    temp = root / "tmp"
    temp.mkdir()
    env = dict(PATH="/usr/bin:/bin", HOME=str(temp), TMPDIR=str(temp),
               LC_ALL="C", TZ="UTC", SOURCE_DATE_EPOCH=str(EPOCH), ZERO_AR_DATE="1",
               CLANG_MODULE_CACHE_PATH=str(temp / "modules"))
    command = [str(binary / case.tool), *case.args]
    (record / "command.json").write_text(json.dumps(command))
    (record / "stdin").write_bytes(case.stdin)
    with (record / "stdout").open("xb") as stdout, (record / "stderr").open("xb") as stderr:
        process = subprocess.run(command, cwd=cwd, env=env, input=case.stdin, timeout=90,
                                 stdout=stdout, stderr=stderr)
    outputs = inventory(cwd, files)
    private = {name: {"mode": mode, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
               for name, (mode, data) in outputs.items()}
    forge.publish(record / "products.json", private)
    require(not any(path.is_file() for path in (temp / "modules").rglob("*")),
            "unexpected implicit module cache product")
    cwd.rename(record / "files")
    temp.rename(record / "scratch")
    (record / "status").write_text(str(process.returncode))
    return Observation(process.returncode, read_bounded(record / "stdout"),
                       read_bounded(record / "stderr"), outputs)


def observe(root: Path, binary: Path, case: Case, label: str, report: dict) -> Observation:
    actual = invoke(root, binary, case, label)
    errors = validate(case, actual)
    if errors:
        report["failures"][label] = errors
    report["invocations"] += 1
    report["artifacts"] += len(actual.outputs)
    report["expected_rejections"] += int(case.exit != 0)
    report["artifact_bytes"] += sum(len(payload) for _, payload in actual.outputs.values())
    report["stream_bytes"] += len(actual.stdout) + len(actual.stderr)
    if binary == root / "driver/bin":
        for alias in ALIASES + EXTRA:
            require(os.readlink(binary / alias) == "clang-23", "changed alias")
    return actual


def compare(report: dict, label: str, left: Observation, right: Observation):
    errors = differences(left, right)
    if errors:
        report["failures"][label] = errors
    report["comparisons"] += 1


def check(root: Path, drivers: dict) -> dict:
    report = dict(drivers={k: v["sha256"] for k, v in drivers.items()},
                  resources=drivers["stock"]["resources"],
                  fixtures=forge.inventory(FIXTURES), harness=forge.digest(Path(__file__)),
                  invocations=0, comparisons=0, artifacts=0, expected_rejections=0,
                  artifact_bytes=0, stream_bytes=0, cross_reads=0, failures={})
    (root / "private").mkdir()
    results = {}
    raw = raw_cases()
    # Compare the new spellings to real native calls as well as to each
    # other. These particular tasks have no path-dependent fields.
    common = cases() + [replace(raw[0], name="alias-c", tool="clang3"),
                        replace(raw[1], name="alias-cxx", tool="clang3++")]
    for side, entry in drivers.items():
        actual = {}
        for suite, target in ((raw, Path(entry["path"]).parent), (common, stage(root, entry))):
            for case in suite:
                label = side + "-" + case.name
                require(case.name not in actual, "ambiguous case name")
                actual[case.name] = observe(root, target, case, label, report)
        check_driver(root / "driver", entry)
        results[side] = actual
    for name, expected in results["stock"].items():
        compare(report, "compare-" + name, expected, results["portman"][name])

    for language in ("c", "cxx"):
        compare(report, "different-names-" + language,
                results["stock"]["native-" + language], results["portman"]["alias-" + language])

    # Recreate both inputs and the exact product of each writer before every
    # read. Missing writer outputs are failures, never skipped evidence.
    baseline = {}
    for side, entry in drivers.items():
        target = stage(root, entry)
        for kind, artifact in CROSS:
            for source in SIDES:
                product = results[source][kind].outputs.get(artifact)
                if product is None or not product[1]:
                    report["failures"][source + "-missing-" + kind] = ["missing-writer"]
                    continue
                case = reader(kind, artifact, product[1])
                label = f"{side}-reads-{source}-{kind}"
                actual = observe(root, target, case, label, report)
                report["cross_reads"] += 1
                if kind in baseline:
                    compare(report, "compare-" + label, baseline[kind], actual)
                else:
                    baseline[kind] = actual
        check_driver(root / "driver", entry)
    require(drivers == driver_pair(*(Path(drivers[k]["path"]) for k in SIDES)), "drivers changed")
    require(report["fixtures"] == forge.inventory(FIXTURES), "fixtures changed")
    report["passed"] = not report["failures"] and report["cross_reads"] == 8
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--control", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--lock", type=Path, required=True)
    args = parser.parse_args()
    with forge.reservation(args.lock):
        drivers = driver_pair(args.control, args.candidate)
        root = forge.fresh(args.out, *(Path(item["path"]).parents[1] for item in drivers.values()))
        report = check(root, drivers)
        forge.publish(root / "behavior.json", report)
    print(json.dumps(report, sort_keys=True))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"behavior: {error}")
