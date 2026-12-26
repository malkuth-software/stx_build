# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Run direct tools at one fixed path. No compiler is on the probe PATH."""
from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
import shutil
import subprocess

from forge import digest, inventory, require

FRONT = 'clang3-cc1'
ASM = 'clang3-cc1as'
RESOURCE = Path('lib/clang/23')
ARM = ('-triple', 'arm64-apple-macosx14.0.0')
X86 = ('-triple', 'x86_64-unknown-linux-gnu')
PROGRAM = b'int main(void) { return 42; }\n'
ELF = b'\x7fELF'
MACH = b'\xcf\xfa\xed\xfe'
BITCODE = b'BC\xc0\xde'
CAP = 16 * 1024 * 1024


@dataclass(frozen=True)
class Case:
    label: str
    tool: str
    args: tuple[str, ...]
    data: bytes = b''
    code: int = 0
    stdout: bytes = b''
    stderr: bytes = b''
    artifact: bytes = b''


@dataclass(frozen=True)
class Answer:
    code: int
    stdout: bytes
    stderr: bytes
    product: bytes


def validate(case, answer):
    require(answer.code == case.code, f'{case.label}: exit {answer.code}')
    for field in ('stdout', 'stderr'):
        actual = getattr(answer, field)
        expected = getattr(case, field)
        require(expected in actual if expected else not actual, f'{case.label}: {field}')
    if case.artifact:
        require(answer.product.startswith(case.artifact), f'{case.label}: missing or wrong object')
    else:
        require(not answer.product, f'{case.label}: unexpected product')


def cases(prefix, plugin):
    core = ('-cc1', *X86)
    source = ('-x', 'c', '-')
    emit = ('-emit-obj', '-o', 'result.o')
    lookup = ('-cc1', '-triple', 'x86_64-unknown-none', '-ffreestanding',
              '-nostdsysteminc', '-E', '-P', *source)
    # Preserve spelling through the call, including the parent component.
    explicit = str(prefix / 'lib/clang') + '/../clang/23'
    includes = b'#include <stddef.h>\nsize_t count;\n'
    load = (*core, '-load', str(plugin), '-plugin', 'print-fns')
    asm = ('-cc1as', *X86, '-filetype', 'obj')
    syntax = ('-fsyntax-only', *source)
    return [
        Case('front-help', FRONT, ('-cc1', '-help'), stdout=b'clang -cc1'),
        Case('front-syntax', FRONT, (*core, *syntax), PROGRAM),
        Case('front-invalid', FRONT, (*core, *syntax), b'int ( {', 1, stderr=b'error:'),
        Case('front-option', FRONT, ('-cc1', '-invalid-portman-option'), code=1, stderr=b'error:'),
        Case('front-file', FRONT, (*core, '-O2', *emit, 'input.cpp'), artifact=ELF),
        Case('front-object-stream', FRONT, ('-cc1', *ARM, '-emit-obj', '-o', '-', *source),
             PROGRAM, stdout=MACH),
        Case('front-nested', FRONT, ('@front.rsp',), artifact=ELF),
        Case('front-resource', FRONT, lookup, includes, stdout=b'size_t count;'),
        Case('front-explicit', FRONT, (*lookup[:1], '-resource-dir', explicit, *lookup[1:]),
             includes, stdout=b'size_t count;'),
        Case('plugin', FRONT, (*load, *source), PROGRAM, stderr=b'top-level-decl: "main"'),
        Case('plugin-error', FRONT, (*load, '-plugin-arg-print-fns', '-an-error', *source),
             PROGRAM, 1, stderr=b"invalid argument '-an-error'"),
        Case('assembly-help', ASM, ('-cc1as', '-help'), stdout=b'clang -cc1as'),
        Case('assembly-nested', ASM, ('@assembler.rsp',), artifact=ELF),
        Case('assembly-stdin', ASM, (*asm, '-o', '-', '-'), b'.text\n  ret\n', stdout=ELF),
        Case('assembly-bad', ASM, (*asm, '-o', 'result.o', '-'), b'.portman_invalid\n', 1,
             stderr=b'error:'),
        Case('bitcode', FRONT, (*core, '-O2', '-emit-llvm-bc', '-o', '-', *source),
             PROGRAM, stdout=BITCODE),
        Case('native-source', FRONT, ('-cc1', *ARM, '-O2', '-S', '-o', '-', *source),
             PROGRAM, stdout=b'_main:'),
    ]


def read_output(path):
    require(path.is_file() and not path.is_symlink() and path.stat().st_size <= CAP,
            f'bad output: {path.name}')
    return path.read_bytes()


def invoke(case, prefix, root, records, env):
    # Preserve each case privately and recreate the same path for the next.
    cwd = root / 'cwd'
    cwd.mkdir()
    record = records / case.label
    record.mkdir()
    inputs = {
        'input.cpp': b'template<unsigned V> struct A { unsigned value = V; };\nA<24> item;\n',
        'input.s': b'.text\n.globl double_it\ndouble_it:\n  addl %edi, %edi\n  ret\n',
        'front.rsp': b'-cc1 @front-options.rsp\n',
        'front-options.rsp': b'-triple x86_64-unknown-linux-gnu -emit-obj -o "result.o" input.cpp\n',
        'assembler.rsp': b'-cc1as @assembler-options.rsp\n',
        'assembler-options.rsp': b'-triple x86_64-unknown-linux-gnu -filetype obj -o "result.o" input.s\n',
    }
    for name, content in inputs.items():
        path = cwd / name
        path.write_bytes(content)
        os.utime(path, (1767225600, 1767225600))
    with (record / 'stdout').open('xb') as out, (record / 'stderr').open('xb') as err:
        status = subprocess.run([prefix / 'bin' / case.tool, *case.args], cwd=cwd,
                                env=env, input=case.data, stdout=out, stderr=err,
                                timeout=120).returncode
    (record / 'status').write_text(str(status))
    cwd.rename(record / 'files')
    cwd = record / 'files'
    expected = set(inputs)
    if case.artifact:
        expected.add('result.o')
    require({item.name for item in cwd.iterdir()} == expected, f'{case.label}: output names')
    for name, before in inputs.items():
        require(read_output(cwd / name) == before, f'{case.label}: overwritten source')
    product = read_output(cwd / 'result.o') if case.artifact else b''
    answer = Answer(status, read_output(record / 'stdout'), read_output(record / 'stderr'), product)
    validate(case, answer)
    return answer


def stage(prefix, images):
    binary = prefix / 'bin'
    binary.mkdir(exist_ok=True)
    for name, image in images.items():
        target = binary / name
        temporary = binary / ('new-' + name)
        require(not os.path.lexists(temporary), 'stale staged executable')
        shutil.copy2(image, temporary)
        os.replace(temporary, target)
        require(not target.is_symlink() and not target.samefile(image)
                and digest(target) == digest(image), 'changed staged product')
    require({p.name for p in binary.iterdir()} == set(images), 'unexpected executable in staging')


def run(out, control, candidate, plugin, env):
    prefix = out / 'isolated'
    resources = inventory(out / RESOURCE)
    for item in (candidate, control):
        require(resources == inventory(item['tree'] / RESOURCE), 'resource inventory mismatch')
    shutil.copytree(out / RESOURCE, prefix / RESOURCE)
    cold = out / 'empty'
    cold.mkdir()
    probe_env = dict(PATH=str(cold), HOME=str(cold), TMPDIR=str(out / 'tmp'),
                     LC_ALL='C', TZ='UTC', SOURCE_DATE_EPOCH='1767225600')
    reference = {}
    checks = 0
    for label, item in [('stock', control), ('portman', candidate), ('independent', candidate)]:
        images = {tool: item['driver'] for tool in (FRONT, ASM)}
        if label == 'independent':
            images = {tool: out / 'bin' / tool for tool in (FRONT, ASM)}
        images['llc'] = item['tree'] / 'bin/llc'
        stage(prefix, images)
        records = out / label
        records.mkdir()
        answers = {}
        for case in cases(prefix, plugin):
            answers[case.label] = invoke(case, prefix, out, records, probe_env)
        asm = Case('native-assembly', ASM, ('-cc1as', *ARM, '-filetype', 'obj',
                   '-o', 'result.o', '-'), answers['native-source'].stdout, artifact=MACH)
        answers[asm.label] = invoke(asm, prefix, out, records, probe_env)
        backend = Case('backend', 'llc', ('-filetype=asm', '-o', '-', '-'),
                       answers['bitcode'].stdout, stdout=b'main:')
        answers[backend.label] = invoke(backend, prefix, out, records, probe_env)
        obj = Case('backend-object', ASM, ('-cc1as', *X86, '-filetype', 'obj',
                   '-o', 'result.o', '-'), answers['backend'].stdout, artifact=ELF)
        answers[obj.label] = invoke(obj, prefix, out, records, probe_env)
        if label == 'stock':
            reference = answers
        else:
            for name, answer in answers.items():
                require(answer == reference[name], f'{label}: different answer for {name}')
                checks += 1
        require(inventory(prefix / RESOURCE) == resources, 'resources changed by tool')

    for tool, bad in ((FRONT, '-cc1as'), (ASM, '-cc1')):
        for name, words in (('absent', ()), ('wrong', (bad, '-o', 'result.o'))):
            case = Case(tool + '-' + name, tool, words, code=1, stderr=b'error: expected')
            invoke(case, prefix, out, records, probe_env)
    # Only the fixed, just-verified source above is linked and executed here.
    sdk_version = subprocess.check_output(['/usr/bin/xcrun', '--sdk', 'macosx',
                                           '--show-sdk-version'], text=True, env=env).strip()
    linker = subprocess.check_output(['/usr/bin/xcrun', '--find', 'ld'], text=True, env=env).strip()
    obj = records / 'native-assembly/files/result.o'
    program = records / 'native-program'
    with (records / 'link.log').open('xb') as log:
        subprocess.run([linker, '-o', program, '-arch', 'arm64', '-platform_version',
                        'macos', '14.0', sdk_version, '-syslibroot', env['SDKROOT'],
                        '-lSystem', obj], check=True, env=env, cwd=records,
                       stdout=log, stderr=subprocess.STDOUT, timeout=120)
    process = subprocess.run([program], cwd=records, capture_output=True, env=probe_env, timeout=15)
    require(process.returncode == 42 and not process.stdout and not process.stderr,
            'wrong result from the component-built executable')
    return dict(cases_per_route=len(reference), comparisons=checks, refused_ports=4,
                native_exit=42, native_object=digest(obj))
