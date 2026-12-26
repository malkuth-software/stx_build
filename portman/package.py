#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Pack, verify or test a relocatable Portman compiler. See distribution/README.md.

Pack and smoke use the source checkout and a trusted build worker. Verify uses
only Python 3.11+ and never loads a program or extracts a file. Supply the digest
from a trusted channel when verifying an archive received from another party.
"""
from __future__ import annotations

import argparse
from contextlib import nullcontext
import gzip
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
PREFIX = 'clang3-23.1.7-macos-arm64'
VERSION = '23.1.7'
RESOURCE = 'lib/clang/23/'
# The M4 Release seed has no resource digest in its build.json. Self-builds
# instead take this value directly from the qualified pair.
M4_SEED_RESOURCES = '6f0da4f4f36220a90b48ebd01ade9f7a507a7c58a4383a678d5e0f77334b41de'
CORE = ('clang-23', 'llc', 'lld')
ALIASES = dict.fromkeys(('clang', 'clang++', 'clang-cl', 'clang-cpp', 'clang3', 'clang3++'), 'clang-23')
ALIASES.update(dict.fromkeys(('ld.lld', 'ld64.lld', 'lld-link', 'wasm-ld'), 'lld'))
COMPONENTS = {'clang3-cc1', 'clang3-cc1as', 'opt', 'llvm-as', 'llvm-dis', 'llvm-ar'}
LICENSES = ('llvm', 'clang', 'lld', 'compiler-rt')
SHARE = 'share/portman/'
NOTICES = {SHARE + project + '-LICENSE.TXT' for project in LICENSES}
NOTICES.update((SHARE + 'STXlib-LICENSE.txt', SHARE + 'Portman-LICENSE.txt'))
SERVICE = 'bin/clang3-service'
CLIENT = 'python/portman/client/'
EXTRAS = {SERVICE, CLIENT + '__init__.py', CLIENT + '__main__.py', SHARE + 'stx_minmallocpp-NOTICE'}
GUIDE = {'README.md', SHARE + 'verify.py'}
LIMIT = 512 * 1024 * 1024
MAX_TOTAL = 2 * 1024 * 1024 * 1024
MAX_MANIFEST = 1024 * 1024
CHUNK = 1024 * 1024
ZERO = bytes(1024)
SOURCE_PINS = {
    'llvm': 'dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c',
    'stxlib': '2707e8038d01bd3ae8883514b607f138d9996a8b',
}


def check(ok, explanation):
    if not ok:
        raise ValueError(explanation)


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def canonical(item):
    return (json.dumps(item, sort_keys=True, separators=(',', ':'), allow_nan=False) + '\n').encode()


def is_digest(value):
    return isinstance(value, str) and re.fullmatch('[0-9a-f]{64}', value) is not None


def exact(stream, count):
    data = stream.read(count)
    check(len(data) == count, 'truncated archive or input')
    return data


def check_macho(commands, count):
    """Require a closed system-only dependency list, even on optional tools."""
    offset = 0
    system = False
    for _ in range(count):
        check(offset + 8 <= len(commands), 'truncated load command')
        op, size = struct.unpack_from('<II', commands, offset)
        end = offset + size
        check(size >= 8 and size % 8 == 0 and end <= len(commands), 'invalid load command')
        # LC_LOAD_DYLIB, weak, re-export, lazy and upward loads.
        if op in (0xC, 0x80000018, 0x8000001F, 0x20, 0x80000023):
            check(size >= 24, 'incomplete library reference')
            start, = struct.unpack_from('<I', commands, offset + 8)
            check(24 <= start < size, 'malformed library name')
            name, sep, _ = commands[offset + start:end].partition(b'\0')
            check(sep and name.startswith((b'/usr/lib/', b'/System/Library/')) and
                  b'..' not in name.split(b'/'), 'non-system dynamic library')
            system = True
        offset = end
    check(offset == len(commands) and system, 'incomplete executable dependencies')


def contents(stream, size, executable, dest=None):
    """Hash and optionally copy exactly size bytes. Never rewrite the image."""
    h = hashlib.sha256()
    labels = False
    if executable:
        check(size >= 32, 'truncated Mach-O header')
        header = exact(stream, 32)
        magic, cpu, _, kind, count, length, _, _ = struct.unpack('<8I', header)
        check((magic, cpu, kind) == (0xfeedfacf, 0x100000C, 2), 'expected thin arm64 Mach-O executable')
        check(0 < count <= 4096 and length <= min(size - 32, CHUNK), 'invalid Mach-O commands')
        commands = exact(stream, length)
        check_macho(commands, count)
        header += commands
    else:
        header = b''
    rest = size - len(header)
    previous = b''
    data = header
    while True:
        h.update(data)
        if dest is not None:
            dest.write(data)
        if executable and not labels:
            window = previous + data
            labels = any(p in window for p in (b'/Users/', b'/Volumes/', b'/var/folders/', b'/home/'))
            previous = data[-16:]
        if rest == 0:
            break
        data = exact(stream, min(CHUNK, rest))
        rest -= len(data)
    entry = dict(bytes=size, sha256=h.hexdigest())
    if executable:
        entry['local_labels'] = labels
    return entry


def file_entry(path, executable):
    mode = path.lstat().st_mode
    check(stat.S_ISREG(mode) and (not executable or mode & 0o111), 'expected regular product: ' + path.name)
    size = path.stat().st_size
    check(0 <= size <= LIMIT, 'unexpected file size: ' + path.name)
    with path.open('rb') as stream:
        return contents(stream, size, executable)


def tool_identity(tree, source):
    """Only two complete producers are admitted, with their actual inputs."""
    import forge
    check(source.name == 'src' and tree.name == 'tree', 'expected prepared ROOT/src and OUT/tree')
    origin = forge.validated_source(source.parent)
    check(origin['kind'] == 'portman' and origin['archive'] == SOURCE_PINS['llvm'] and
          origin['stxlib'] == SOURCE_PINS['stxlib'], 'expected pinned Portman source')
    owner = tree.parent
    plan = forge.read_manifest(owner / 'plan.json')
    check(plan['source'] == origin, 'build and source disagree')
    if plan.get('action') == 'self':
        proof = forge.read_manifest(owner / 'qualification.json')
        check(proof['verdict'] == 'fixed_point' and proof['action'] == 'self' and
              proof['source_kind'] == 'portman' and proof['source_sha256'] == origin['llvm_sha256']
              and is_digest(proof['resources_sha256']), 'self-build not qualified')
        resources = proof['resources_sha256']
        first, last = proof['trials']
        check(proof['target_profile_sha256'] == plan['profile_sha256']
              and proof['target_order_sha256'] == plan['order_sha256']
              and first['driver_sha256'] == plan['drivers']['B']['sha256']
              and first['products'] == last['products'] and
              first['manifest_sha256'] == last['manifest_sha256'] and
              last['driver_sha256'] == first['products']['clang-23']
              and all(row['exit'] == row['different'] == 0 for row in (first, last)),
              'inconsistent bootstrap chain')
        products = last['products']
        options = plan
        build = 'fixed_point'
    else:
        record = forge.read_manifest(owner / 'build.json')
        check(record['source'] == origin and record['options'] == plan['options'] and
              record['options']['instrument'] is False, 'expected completed, non-instrumented build')
        options = record['options']
        products = record['products']
        build = 'seeded'
        resources = M4_SEED_RESOURCES
    check(set(products) == set(CORE), 'unexpected tool set')
    return dict(build=build, resources=resources, source=origin['llvm_sha256'], fork=origin['stxlib_sha256'],
                order=options['order_sha256'], profile=options['profile_sha256']), dict(products)


def from_tree(args):
    import forge
    tree = args.tree.resolve(strict=True)
    source = args.source.resolve(strict=True)
    origin, products = tool_identity(tree, source)
    binaries = tree / 'bin'
    check(not binaries.is_symlink(), 'linked tool directory')
    inputs = {'bin/' + name: binaries / name for name in CORE}
    for name, target in ALIASES.items():
        if name not in ('clang3', 'clang3++'):
            check((binaries / name).is_symlink() and os.readlink(binaries / name) == target,
                  'wrong alias in build: ' + name)
    inputs['README.md'] = HERE / 'distribution/USAGE.md'
    inputs[SHARE + 'verify.py'] = HERE / 'package.py'
    inputs[SHARE + 'Portman-LICENSE.txt'] = HERE.parent / 'LICENSE'
    stx = source.parent / 'stxlib'
    inputs[SHARE + 'STXlib-LICENSE.txt'] = stx / 'LICENSE'
    for project in LICENSES:
        inputs[SHARE + project + '-LICENSE.TXT'] = source / project / 'LICENSE.TXT'
    if args.service:
        report = forge.read_manifest(args.service_report)
        check(report['passed'] is True and report['images']['compiler'] == products['clang-23'],
              'service did not pass with this compiler')
        products['clang3-service'] = report['images']['service']
        check(args.service.name == 'clang3-service', 'unexpected controller name')
        inputs[SERVICE] = args.service
        inputs[SHARE + 'stx_minmallocpp-NOTICE'] = stx / 'src/state/stx_minmallocpp/NOTICE'
        for name in ('__init__.py', '__main__.py'):
            inputs[CLIENT + name] = HERE / 'client' / name
        check(sha(inputs[CLIENT + '__init__.py']) == report['client'], 'untested service client')
    if args.components:
        report = forge.read_manifest(args.component_report)
        extra = report['products']
        check(not args.components.is_symlink(), 'linked component directory')
        check(report['passed'] is True and report['compiler'] == products['clang-23']
              and extra and set(extra) <= COMPONENTS, 'invalid components or mismatched compiler')
        for name, value in extra.items():
            products[name] = value
            inputs['bin/' + name] = args.components / name
    # The release resource scope is exact. A stale log, an absolute symlink
    # or an installed runtime cannot slip in through a recursive copy.
    resources = tree / RESOURCE
    check(resources.resolve(strict=True) == resources and forge.inventory(resources) == origin['resources'],
          'changed or external resource tree')
    for path in resources.rglob('*'):
        check(not path.is_symlink(), 'linked resource')
        if not path.is_dir():
            inputs[path.relative_to(tree).as_posix()] = path
    files = {}
    for name, path in inputs.items():
        files[name] = file_entry(path, name.startswith('bin/'))
    for name, expected in products.items():
        check(files['bin/' + name]['sha256'] == expected, 'wrong tool: ' + name)
    check(len(set(products.values())) == len(products), 'duplicate tool image')
    record = dict(format=1, version=VERSION, host='arm64-apple-macos', pins=SOURCE_PINS,
                  origin=origin, files=files, aliases=ALIASES)
    validate(record)
    return inputs, record


def validate(record):
    check(set(record) == {'format', 'version', 'host', 'pins', 'origin', 'files', 'aliases'}
          and record['format'] == 1 and record['version'] == VERSION and record['host'] == 'arm64-apple-macos'
          and record['pins'] == SOURCE_PINS and record['aliases'] == ALIASES, 'unexpected package type')
    origin = record['origin']
    check(set(origin) == {'build', 'resources', 'source', 'fork', 'profile', 'order'} and
          origin['build'] in ('seeded', 'fixed_point') and
          all(is_digest(origin[k]) for k in ('source', 'fork', 'resources')) and
          all(origin[k] is None or is_digest(origin[k]) for k in ('profile', 'order')), 'invalid provenance')
    files = record['files']
    required = NOTICES | GUIDE | {'bin/' + tool for tool in CORE} | {RESOURCE + 'include/stddef.h'}
    check(isinstance(files, dict), 'invalid file map')
    if SERVICE in files:
        required |= EXTRAS
    check(required <= files.keys() and len(files) <= 8192, 'incomplete or oversized package')
    allowed = required | {'bin/' + tool for tool in COMPONENTS}
    resources = hashlib.sha256()
    total = 0
    folded = set()
    images = set()
    for name in sorted(files):
        parts = PurePosixPath(name).parts
        check(re.fullmatch('[A-Za-z0-9_+./-]+', name) and '/'.join(parts) == name and
              '..' not in parts and 0 < len(parts) <= 24 and not name.startswith('/'), 'invalid member name')
        check(name.lower() not in folded and not any('/'.join(parts[:length]).lower() in folded
              for length in range(1, len(parts))), 'conflicting package members')
        folded.add(name.lower())
        entry = files[name]
        fields = {'bytes', 'sha256'}
        if name.startswith('bin/'):
            fields.add('local_labels')
            check(type(entry['local_labels']) is bool and entry['sha256'] not in images, 'bad image record')
            images.add(entry['sha256'])
        check(set(entry) == fields and type(entry['bytes']) is int and
              0 <= entry['bytes'] <= LIMIT and is_digest(entry['sha256']), 'invalid file record')
        total += entry['bytes']
        if name.startswith(RESOURCE + 'include/'):
            resources.update(name[len(RESOURCE):].encode() + b'\0\0' + bytes.fromhex(entry['sha256']))
        else:
            check(name in allowed and entry['bytes'] > 0, 'unrecognized or empty package input')
    check(total <= MAX_TOTAL and resources.hexdigest() == origin['resources'], 'resource or size mismatch')


def header(name, length=0, target=''):
    # Construct the only form accepted on read. No extensions, integer
    # overflows, device entries, hardlinks or arbitrary link destinations.
    item = tarfile.TarInfo(f'{PREFIX}/{name}')
    item.size = length
    item.mode = 0o755 if name.startswith('bin/') else 0o644
    if target:
        item.type, item.linkname, item.mode = tarfile.SYMTYPE, target, 0o777
    return item.tobuf(format=tarfile.USTAR_FORMAT)


def padding(length):
    return bytes(-length % 512)


def write_archive(path, inputs, record):
    payload = canonical(record)
    check(len(payload) <= MAX_MANIFEST, 'manifest too large')
    with path.open('xb') as raw, gzip.GzipFile(filename='', mode='wb', fileobj=raw,
                                               compresslevel=6, mtime=0) as output:
        output.write(header('manifest.json', len(payload)))
        output.write(payload)
        output.write(padding(len(payload)))
        for name, entry in sorted(record['files'].items()):
            output.write(header(name, entry['bytes']))
            with inputs[name].open('rb') as source:
                check(contents(source, entry['bytes'], name.startswith('bin/'), output) == entry
                      and not source.read(1), 'input changed while packing: ' + name)
            output.write(padding(entry['bytes']))
        for name, target in sorted(ALIASES.items()):
            output.write(header('bin/' + name, target=target))
        output.write(ZERO)


def accept(stream, expected):
    check(exact(stream, len(expected)) == expected, 'invalid member, order or padding')


def read_archive(path, expected=None, destination=None):
    """Validate before any extraction. Write only to a fresh, caller-owned root."""
    check(not path.is_symlink() and path.is_file() and path.stat().st_size <= MAX_TOTAL + 64 * CHUNK, 'invalid archive size')
    checksum = sha(path)
    check(expected is None or checksum == expected, 'archive digest mismatch')
    with gzip.open(path, 'rb') as reader:
        first = exact(reader, 512)
        length = int(first[124:135], 8)
        check(0 < length <= MAX_MANIFEST and first == header('manifest.json', length), 'missing manifest')
        payload = exact(reader, length)
        accept(reader, padding(length))
        record = json.loads(payload)
        check(payload == canonical(record), 'noncanonical manifest')
        validate(record)
        if destination:
            destination.mkdir(mode=0o700)
            with (destination / 'manifest.json').open('xb') as f:
                f.write(payload)
        for name, entry in sorted(record['files'].items()):
            length = entry['bytes']
            accept(reader, header(name, length))
            image = name.startswith('bin/')
            if destination:
                file = destination / name
                file.parent.mkdir(parents=True, exist_ok=True)
            with file.open('xb') if destination else nullcontext() as writer:
                actual = contents(reader, length, image, writer)
            check(entry == actual, 'content mismatch: ' + name)
            accept(reader, padding(length))
            if destination:
                file.chmod(0o755 if image else 0o644)
        # No writes can follow a symlink. Targets are flat, fixed and checked.
        for name, target in sorted(ALIASES.items()):
            accept(reader, header('bin/' + name, target=target))
            if destination:
                (destination / 'bin' / name).symlink_to(target)
        accept(reader, ZERO)
        check(not reader.read(1), 'unexpected archive suffix')
    return dict(archive_sha256=checksum, manifest_sha256=hashlib.sha256(payload).hexdigest(),
                compiler=record['files']['bin/clang-23']['sha256'], origin=record['origin'],
                local_labels=sorted(name for name, entry in record['files'].items()
                                    if entry.get('local_labels')), files=len(record['files']),
                aliases=len(ALIASES), service=SERVICE in record['files'])


def pack(args):
    path = args.out.absolute()
    check(not os.path.lexists(path), 'fresh archive name required')
    check(bool(args.service) == bool(args.service_report) and
          bool(args.components) == bool(args.component_report), 'missing optional component or proof')
    for source in (args.tree, args.source.parent, HERE.parent):
        check(not path.resolve().is_relative_to(source.resolve()), 'output overlaps an input tree')
    inputs, record = from_tree(args)
    with tempfile.TemporaryDirectory(dir=path.parent) as stage:
        private = Path(stage) / 'payload'
        write_archive(private, inputs, record)
        report = read_archive(private)
        private.chmod(0o600)
        # An exclusive hard link publishes a verified inode without replacing
        # a concurrent file, even a broken symlink. Staging is on this volume.
        os.link(private, path)
    return report


def smoke(args):
    """Only the trusted build worker may execute the supplied installation."""
    import forge
    check(platform.system() == 'Darwin' and platform.machine() == 'arm64', 'use the Arm64 macOS build worker')
    check(is_digest(args.sha256), 'trusted archive SHA-256 required')
    with forge.reservation(args.lock):
        out = forge.fresh(args.out, args.archive)
        prefix = out / 'Portman relocated'
        report = read_archive(args.archive, args.sha256, prefix)
        check(sha(args.archive) == args.sha256, 'archive changed during verification')
        binary = prefix / 'bin'
        env = dict(PATH='/usr/bin:/bin', HOME=str(out), TMPDIR=str(out),
                   LC_ALL='C', TZ='UTC', PYTHONDONTWRITEBYTECODE='1',
                   CLANG_MODULE_CACHE_PATH=str(out / 'modules'))
        runs = []

        def invoke(label, argv, data=b''):
            result = subprocess.run(argv, input=data, cwd=out, env=env, capture_output=True, timeout=120)
            (out / (label + '.log')).write_bytes(result.stdout + result.stderr)
            check(result.returncode == 0, f'failed probe: {label}')
            runs.append(label)
            return result.stdout

        sdk = invoke('sdk', ['/usr/bin/xcrun', '--sdk', 'macosx', '--show-sdk-path']).strip().decode()
        check((Path(sdk) / 'SDKSettings.json').is_file(), 'missing macOS SDK')
        for driver in ('clang', 'clang++', 'clang3', 'clang3++'):
            resource = invoke(driver + '-resource', [binary / driver, '-print-resource-dir'])
            check(Path(os.fsdecode(resource.strip())).samefile(prefix / RESOURCE), 'wrong resource directory')
        version = invoke('version', [binary / 'clang3', '--version'])
        check(('clang version ' + VERSION).encode() in version, 'wrong compiler version')
        check(b'portman_ok' in invoke('preprocess', [binary / 'clang-cpp', '-P', '-x', 'c', '-'],
                                       b'#define OK portman_ok\nOK\n'), 'preprocessor mode')
        (out / 'entry.c').write_bytes((HERE / 'tests/behavior/words.c').read_bytes())
        invoke('cl', [binary / 'clang-cl', '--target=x86_64-pc-windows-msvc', '/nologo', '/X',
                      '/TC', '/c', 'entry.c', '/Foentry.obj'])
        check((out / 'entry.obj').read_bytes()[:2] == b'\x64\x86', 'missing x86-64 COFF')
        invoke('codegen', [binary / 'llc', '-mtriple=x86_64-unknown-linux-gnu', '-filetype=obj',
                           '-o', 'entry.o', '-'], b'define i32 @answer() { ret i32 42 }\n')
        check((out / 'entry.o').read_bytes()[:4] == b'\x7fELF', 'missing ELF')
        for name in ('ld.lld', 'ld64.lld', 'lld-link', 'wasm-ld'):
            invoke(name, [binary / name, '--version'])
        if (binary / 'clang3-cc1').exists():
            invoke('frontend', [binary / 'clang3-cc1', '-cc1', '-triple', 'arm64-apple-macos14',
                                '-emit-obj', '-o', 'cc1.o', 'entry.c'])
            check((out / 'cc1.o').read_bytes()[:4] == b'\xcf\xfa\xed\xfe', 'missing frontend object')
        if (binary / 'clang3-cc1as').exists():
            invoke('assembler', [binary / 'clang3-cc1as', '-cc1as', '-triple', 'arm64-apple-macos14',
                                 '-filetype', 'obj', '-o', 'cc1as.o', '-'], b'.text\n.globl _sample\n_sample:\n  ret\n')
            check((out / 'cc1as.o').read_bytes()[:4] == b'\xcf\xfa\xed\xfe', 'missing assembly object')
        invoke('compile', [binary / 'clang3++', '-std=c++20', '-isysroot', sdk, '-O2',
                           '-fuse-ld=lld', '--ld-path=' + str(binary / 'ld64.lld'),
                           '-o', 'application', HERE / 'distribution/hello.cpp'])
        invoke('execute', [out / 'application'])
        if report['service']:
            service = [sys.executable, '-B', '-m', 'portman.client', '--service', binary / 'clang3-service',
                       '--bin', binary, 'clang3', '--version']
            env['PYTHONPATH'] = str(prefix / 'python')
            check(invoke('service', service) == version, 'controller and native driver disagree')
        report['passed'] = True
        report['probes'] = runs
        forge.publish(out / 'smoke.json', report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest='action', required=True)
    create = modes.add_parser('pack')
    create.add_argument('--tree', required=True, type=Path)
    create.add_argument('--source', required=True, type=Path)
    create.add_argument('--out', required=True, type=Path)
    create.add_argument('--service', type=Path)
    create.add_argument('--service-report', type=Path)
    create.add_argument('--components', type=Path)
    create.add_argument('--component-report', type=Path)
    verify = modes.add_parser('verify')
    test = modes.add_parser('smoke')
    for sub in (verify, test):
        sub.add_argument('--archive', required=True, type=Path)
        sub.add_argument('--sha256', required=sub is test)
    test.add_argument('--out', required=True, type=Path)
    test.add_argument('--lock', required=True, type=Path)
    args = parser.parse_args()
    if args.action == 'verify':
        result = read_archive(args.archive, args.sha256)
    elif args.action == 'pack':
        result = pack(args)
    else:
        result = smoke(args)
    print(json.dumps(result, sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except (ValueError, KeyError, RuntimeError, OSError, EOFError, TypeError, RecursionError,
            struct.error, zlib.error, subprocess.SubprocessError) as error:
        sys.exit(f'package: {error}')
