#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""D08 downstream compiler qualification. See downstream.md for use and limits."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import gzip
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import signal
import stat
import subprocess
import sys
import tarfile
import time
import tomllib
import xml.etree.ElementTree as ET

import forge
from forge import digest, publish, read_manifest, require
import judge


@dataclass(frozen=True)
class Pin:
    repo: str
    commit: str
    tree: str
    count: int
    size: int

    def filename(self):
        return f'{self.repo}-{self.commit}.tar.gz'


LIB = Pin('stxlib', forge.STX_REVISION,
          '3092234d87c498b7a300c6ad22f895dc3bc67495', 3718, 49031991)
STX = Pin('stx', '2629cb3df1f520778631e2898ce935ab200c6f27',
          'cdb1b6e56bef0a977a759a18448d359cc402a59f', 2038, 32000883)
STX_LIB = Pin('stxlib', '3ab72e4db014d0b62032fb627d1b286d1d23a58d',
              '8797ee40555e37531e7c57c16c7ff536c8bc3d93', 2197, 40071238)
FORMS = Pin('gui_forms', '9c79a131f400f84f7c3146a5417d029b8b593605',
            '2656d2f3a591bbc1111ea892d5586ca00de95f98', 6388, 141977101)
FORMS_STX = Pin('stx', '535cbdc509adbccf2b0aa3996a9ccd02f9550d8c',
                '4873665f710d8a570f8088845bb575cf9f8a2810', 2011, 31749705)
FORMS_LIB = Pin('stxlib', 'a2b1de52104ecc3b28eb44c1ae1b0b2041a2cc9e',
                'dbe3243bdee50c9935fbcf14f46084ef41add0ac', 1925, 35691432)
HARNESS = Pin('template_harness', '55be3f61b3060afb92f407119535f39ee39f0bbd',
              '15b7363045e0eabdbc1d051d1f4cfc85763fcad9', 480, 4749758)
SUITES = {'stxlib': (LIB,), 'stx': (STX, STX_LIB),
          'gui_forms': (FORMS, FORMS_STX, FORMS_LIB, HARNESS)}
RUNTIME = '402bd5cd70c982ded689994f9b68ed976b18f3c5d167c71b48c1400920375611'
LINKER = 'f77a78f00b25762d5b361dd0adba1bc9dcc2a3c9ac3b595a45cd6503fa325571'
BUDGET = 2 * 2**30
FLOOR = 5 * 2**30


def snapshot(args):
    """Export named public commits, never the user's working tree or Git data."""
    repos = args.repos.resolve(strict=True)
    selected = (args.suite,) if args.suite else tuple(SUITES)
    pins = [pin for name in selected for pin in SUITES[name]]
    out = forge.fresh(args.out, *[repos / pin.repo for pin in pins])
    env = dict(PATH=os.environ['PATH'], GIT_NO_REPLACE_OBJECTS='1',
               GIT_NO_LAZY_FETCH='1', GIT_ALLOW_PROTOCOL='', GIT_TERMINAL_PROMPT='0',
               GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull, LC_ALL='C')
    record = {}
    for pin in pins:
        cmd = ['git', '-C', str(repos / pin.repo)]
        tree = subprocess.check_output([*cmd, 'rev-parse', '--verify', pin.commit + '^{tree}'],
                                       env=env, text=True).strip()
        require(tree == pin.tree, f'wrong Git tree for {pin.commit}')
        target = out / pin.filename()
        with target.open('xb') as stream, gzip.GzipFile(filename='', mode='wb', compresslevel=1,
                                                        fileobj=stream, mtime=0) as compressed:
            with subprocess.Popen([*cmd, 'archive', '--format=tar', pin.commit],
                                  env=env, stdout=subprocess.PIPE) as job:
                shutil.copyfileobj(job.stdout, compressed)
                require(job.wait() == 0, 'git archive failed')
        record[pin.filename()] = dict(commit=pin.commit, tree=tree, sha256=digest(target))
        print('archived', pin.repo, pin.commit, flush=True)
    publish(out / 'inputs.json', record)


def git_object(kind, size):
    # Git object identity for these repositories. Each pin includes its Git tree
    # as well as the commit recorded in the unmodified archive's PAX comment.
    hasher = hashlib.sha1(usedforsecurity=False)
    hasher.update(f'{kind} {size}\0'.encode())
    return hasher


def tree_hash(entries):
    """Reassemble canonical Git tree bytes bottom-up from checked archive members."""
    nodes = {}
    for path, mode, oid in entries:
        nodes.setdefault(path.parent, []).append((os.fsencode(path.name), mode, oid))
    parents = set()
    for parent in nodes:
        parents.add(parent)
        parents.update(parent.parents)
    for folder in sorted(parents, key=lambda path: -len(path.parts)):
        pieces = []
        # In Git's tree order a directory compares with a trailing slash.
        for name, mode, oid in sorted(nodes.get(folder, [])):
            pieces.append(mode + b' ' + name.rstrip(b'/') + b'\0' + oid)
        data = b''.join(pieces)
        result = git_object('tree', len(data))
        result.update(data)
        if not folder.parts:
            return result.hexdigest()
        entry = os.fsencode(folder.name) + b'/', b'40000', result.digest()
        nodes.setdefault(folder.parent, []).append(entry)
    raise ValueError('empty tree')


def unpack(inputs, pin, destination):
    archive = inputs / pin.filename()
    record = read_manifest(inputs / 'inputs.json')[archive.name]
    require(record['commit'] == pin.commit and record['tree'] == pin.tree and
            record['sha256'] == digest(archive), 'archive or selection differs')
    destination.mkdir()
    entries = []
    total = 0
    with tarfile.open(archive, 'r|gz') as source:
        require(source.pax_headers.get('comment') == pin.commit, 'wrong git archive revision')
        for index, member in enumerate(source):
            name = Path(member.name)
            require(index < 32768 and name.parts and not name.is_absolute() and '..' not in name.parts
                    and len(name.parts) <= 64 and member.name == name.as_posix()
                    and not any(part.lower() == '.git' for part in name.parts),
                    'invalid archived path')
            if member.isdir():
                continue
            require(member.isreg() and not member.issparse() and 0 <= member.size <= 64 * 2**20
                    and len(entries) < pin.count, 'invalid archived member')
            path = destination / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with source.extractfile(member) as data, path.open('xb') as stream:
                # Only these two files request CRLF on checkout. Reconstitute
                # their committed LF bytes before comparing the exact tree.
                if pin == HARNESS and member.name in ('bootstrap.ps1', 'new_app.ps1'):
                    require(member.size <= 2048, 'oversize harness script')
                    contents = data.read().replace(b'\r\n', b'\n')
                    blob = git_object('blob', len(contents))
                    blob.update(contents)
                    stream.write(contents)
                else:
                    blob = git_object('blob', member.size)
                    while block := data.read(65536):
                        blob.update(block)
                        stream.write(block)
                    require(stream.tell() == member.size, 'short archive member')
                total += stream.tell()
                require(total <= pin.size, 'archive size exceeds pin')
            executable = bool(member.mode & 0o111)
            path.chmod(0o755 if executable else 0o644)
            os.utime(path, (member.mtime, member.mtime))
            entries.append((name, b'100755' if executable else b'100644', blob.digest()))
    require(len(entries) == pin.count and total == pin.size and tree_hash(entries) == pin.tree,
            f'source files disagree with {pin.commit}')


# The allocator check deliberately includes a second, separately linked owner.
LIB_TESTS = tuple(f'stxlib_{name}_tests' for name in (
    'memory', 'vocabulary', 'owned_vocabulary', 'owned_text', 'ascii_search',
    'heap', 'transcode', 'allocator_two_module', 'path', 'frozen_map',
    'hash_map', 'ordered_map', 'syntax', 'numeric_text', 'json', 'json_number',
    'glyph_shape', 'xml_bounded', 'crc32c'))
STX_REQUIRED = ('stx_zlib_deflate_oracle', 'stx_zlib_inflate_tests', 'stx_png_decoder_tests',
                'stx_svg_tests', 'stx_fontpack_tests', 'stx_map_tests', 'stx_raster3d_tests',
                'stx_skia_render_contract', 'stx_vorbis_c_adapter', 'stx_rtf2md_rtf_corpus_tests',
                'stx_json_reader_tests', 'stx_json_memory_below', 'stx_json_suite_tests')


def qualified(root, kind):
    proof = read_manifest(root / 'qualification.json')
    plan = read_manifest(root / 'plan.json')
    first, second = proof['trials']
    require(proof['action'] == 'self' and proof['verdict'] == 'fixed_point' and
            proof['source_kind'] == kind == plan['source']['kind'] and
            proof['source_sha256'] == plan['source']['llvm_sha256'] and
            first['manifest_sha256'] == second['manifest_sha256'] and
            first['products'] == second['products'] and
            first['driver_sha256'] == plan['drivers']['B']['sha256'] and
            second['driver_sha256'] == first['products']['clang-23'] and
            all(t['exit'] == t['different'] == 0 for t in proof['trials']),
            'requires an intact self-built compiler')
    identity = judge.driver_identity(root / 'tree/bin/clang-23')
    require(identity['sha256'] == second['products']['clang-23'] and
            identity['resources'] == proof['resources_sha256'], 'compiler or resources changed')
    return identity


def observed_size(root):
    measured = subprocess.check_output(['/usr/bin/du', '-sk', root], timeout=60)
    size = int(measured.split()[0]) * 1024
    require(size <= BUDGET and shutil.disk_usage(root).free >= FLOOR,
            'run exceeds storage budget or free-space floor')
    return size


class Trial:
    """Keep logs in a separate per-role directory at a fixed build path."""
    def __init__(self, root, role, binary, sdk):
        self.root = root
        self.role = role
        self.record = root / role
        self.record.mkdir()
        self.work = root / 'work'
        self.work.mkdir()
        self.tree = self.work / 'build'
        self.bin = binary
        temp = self.work / 'tmp'
        temp.mkdir()
        self.env = dict(PATH=f'{binary}:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin',
                        HOME=str(self.work), TMPDIR=str(temp), SDKROOT=str(sdk),
                        CMAKE_BUILD_PARALLEL_LEVEL='4', CC=str(binary / 'clang'),
                        CXX=str(binary / 'clang++'), OBJCXX=str(binary / 'clang++'),
                        SOURCE_DATE_EPOCH='1767225600', ZERO_AR_DATE='1',
                        CLANG_MODULE_CACHE_PATH=str(temp / 'modules'), LC_ALL='C', TZ='UTC',
                        PYTHONDONTWRITEBYTECODE='1', GIT_NO_LAZY_FETCH='1', GIT_ALLOW_PROTOCOL='')
        self.peak = observed_size(root)

    def run(self, name, command, expected=0, timeout=1800):
        path = self.record / (name + '.log')
        judge.status(self.root, name, role=self.role)
        deadline = time.monotonic() + timeout
        with path.open('xb') as log:
            child = subprocess.Popen(command, cwd=self.work, env=self.env, stdout=log,
                                     stderr=subprocess.STDOUT, start_new_session=True)
            try:
                while child.poll() is None:
                    try:
                        child.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        self.peak = max(self.peak, observed_size(self.root))
                        require(time.monotonic() < deadline, 'timeout in ' + name)
            finally:
                if child.poll() is None:
                    try:
                        os.killpg(child.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    child.wait()
        require(child.returncode == expected, f'{name} exit {child.returncode}, inspect {path}')
        return path


def inputs_for(suite, inputs, base):
    for pin in SUITES[suite]:
        unpack(inputs, pin, base / pin.repo)
    for pin, dependency in zip(SUITES[suite], SUITES[suite][1:]):
        # The harness is a direct dependency of GUI.Forms, not STXlib.
        role = 'harness' if dependency == HARNESS else dependency.repo
        owner = FORMS if dependency == HARNESS else pin
        lock = base / owner.repo / (role + '.lock')
        entry = tomllib.loads(lock.read_text())[role]
        require(entry['repository'] == 'malkuth-software/' + dependency.repo and
                entry['commit'] == dependency.commit, 'changed downstream lock')


def prepare_sdk(root, control, runtime, linker):
    pinned = tomllib.loads((root / 'src/template_harness/harness/toolchain.lock').read_text())
    require(linker.name == 'ld64.lld' and
            digest(linker) == LINKER == pinned['lld']['program_sha256'], 'wrong GUI.Forms linker')
    require(digest(runtime) == RUNTIME == pinned['runtime']['llvm-23.1.7-macos14']['sha256'],
            'wrong GUI.Forms C++ runtime')
    # The digest commits to the published directory structure, including links.
    prefix = root / 'runtime'
    prefix.mkdir()
    subprocess.run(['/usr/bin/tar', '-xf', runtime, '-C', prefix, '--strip-components', '1'],
                   check=True)
    for name in ('include/c++/v1/vector', 'lib/libc++.a', 'lib/libc++abi.a',
                 'lib/libunwind.a', 'runtime-manifest.json'):
        require((prefix / name).is_file(), f'missing runtime member {name}')
        require((prefix / name).resolve().is_relative_to(prefix), 'external runtime member')
    require(digest(runtime) == RUNTIME, 'runtime changed')
    # Use a single reference header union for the native plugin, including .inc
    # files produced by TableGen. No implementation libraries are copied.
    plan = read_manifest(control / 'plan.json')
    src = Path(plan['path'])
    require(forge.validated_source(src) == plan['source'], 'reference source changed')
    generated = control / 'tree'
    manifest = read_manifest(control / 'trial-002/manifest.json')
    proof = read_manifest(control / 'qualification.json')
    require(digest(control / 'trial-002/manifest.json') == proof['trials'][1]['manifest_sha256'],
            'changed stock build manifest')
    dest = root / 'llvm/include'
    for source in (src / 'src/llvm/include', src / 'src/clang/include',
                   generated / 'include', generated / 'tools/clang/include'):
        for path in source.rglob('*'):
            name = path.relative_to(source)
            if (name.parts[0] not in ('llvm', 'llvm-c', 'clang', 'clang-c')
                    or path.suffix not in ('.h', '.inc', '.def', '.hpp', '.td', '.gen')
                    or not path.is_file()):
                continue
            require(path.resolve().is_relative_to(source), 'foreign header')
            if path.is_relative_to(generated):
                item = manifest.get(str(path.relative_to(generated)))
                if item:
                    require(item['sha256'] == digest(path), 'generated header changed')
            file = dest / name
            if file.exists():
                require(digest(file) == digest(path), f'conflicting stock headers: {name}')
                continue
            file.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, file)
    for name in ('llvm/Config/llvm-config.h', 'clang/Basic/Version.inc', 'clang/AST/ASTConsumer.h'):
        require((dest / name).is_file(), 'missing stock header ' + name)
    version = subprocess.check_output([linker, '--version'], text=True, timeout=15).strip()
    require(version == 'gf1 LLD 23.1.7', 'unexpected pinned linker version')
    return dict(runtime=RUNTIME, linker=LINKER, linker_version=version, headers=forge.inventory(dest))


def configure(trial, suite, sdk, linker):
    src = trial.root / 'src'
    options = ['cmake', '-G', 'Ninja', '-B', trial.tree, '-S', src / suite,
               '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
               '-DCMAKE_OSX_ARCHITECTURES=arm64', f'-DCMAKE_OSX_SYSROOT={sdk}',
               '-DFETCHCONTENT_FULLY_DISCONNECTED=ON', '-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE',
               '-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE']
    if suite != 'gui_forms':
        options.extend(('-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0', '-DSTXLIB_STATE_SHARED=ON',
                        '-DSTXLIB_ALLOCATOR=stx_minmallocpp'))
    if suite == 'stxlib':
        options.append('-DSTXLIB_TESTS=ON')
        targets = LIB_TESTS
    else:
        options.append(f'-DFETCHCONTENT_SOURCE_DIR_STXLIB={src / "stxlib"}')
        targets = ('all',)
        if suite == 'gui_forms':
            trial.env.update(GUI_FORMS_LLVM_RUNTIME=str(trial.root / 'runtime'),
                             HARNESS_LLD_OVERRIDE=str(linker), HARNESS_MACOS_SDK=str(sdk))
            options.extend((f'-DCMAKE_TOOLCHAIN_FILE={src / "gui_forms/cmake/llvm.cmake"}',
                            f'-DFETCHCONTENT_SOURCE_DIR_GUI_FORMS_STX={src / "stx"}',
                            f'-DGUI_FORMS_LLVM_ROOT={trial.root / "llvm"}',
                            '-DGUI_FORMS_BUILD_FORM_COMPILER=ON',
                            '-DGUI_FORMS_EFFECT_VERIFY_REQUIRED=ON'))
            targets = ('gui_forms_form_compiler',)
    trial.run('configure', options)
    return targets


def cache_values(filename):
    values = {}
    for line in filename.read_text().splitlines():
        if line.startswith(('#', '//')) or '=' not in line:
            continue
        item, value = line.split('=', 1)
        values[item.split(':', 1)[0]] = value
    return values


def check_graph(trial, suite, targets, sdk, linker):
    tree = trial.tree
    caches = [tree]
    if suite == 'gui_forms':
        caches.extend((tree / 'stx-package-build', tree / 'localizable_plugin/build'))
    graphs = {}
    for part in caches:
        data = cache_values(part / 'CMakeCache.txt')
        require(data['CMAKE_BUILD_TYPE'] == 'Release' and Path(data['CMAKE_OSX_SYSROOT']).samefile(sdk),
                'unexpected SDK or configuration')
        require(not any(value and name.endswith(('_COMPILER_LAUNCHER', '_LINKER_LAUNCHER'))
                        for name, value in data.items()), 'external launcher')
        for language, name in (('CXX', 'clang++'), ('C', 'clang'), ('OBJCXX', 'clang++')):
            key = 'CMAKE_' + language + '_COMPILER'
            if key in data or language == 'CXX':
                require(Path(data[key]) == trial.bin / name, 'unexpected nested compiler')
        if suite == 'gui_forms':
            if part != tree / 'localizable_plugin/build':
                require(Path(data['GUI_FORMS_LLD']).samefile(linker), 'wrong nested linker')
                require(data.get('GUI_FORMS_STATIC_CXX_RUNTIME') == 'ON', 'non-static runtime')
            if part == tree:
                require(data.get('GUI_FORMS_LOCALIZABLE_PLUGIN_PROBED'), 'plugin probe failed')
                probe = (tree / 'localizable_plugin/probe.o').read_bytes()
                require(b'GUIFormsLocalizableProbe' in probe and b'GUIForms' in probe,
                        'missing plugin output')
        else:
            require(data.get('STXLIB_ALLOCATOR') == 'stx_minmallocpp'
                    and data.get('STXLIB_STATE_SHARED') == 'ON', 'wrong STXlib state')
        args = ['ninja', '-C', part, '-t', 'commands']
        if part == tree:
            args.extend(targets)
        graph = subprocess.check_output(args, env=trial.env, cwd=trial.work, timeout=60)
        require(os.fsencode(trial.bin / 'clang++') in graph and b'ccache ' not in graph,
                'missing or cached compiler')
        if part == tree and suite == 'gui_forms':
            require(b'-fplugin=' in graph and b'gui_forms_casts' in graph,
                    'plugin disabled in actual application graph')
        graphs[str(part.relative_to(tree))] = hashlib.sha256(graph).hexdigest()
    database = tree / 'compile_commands.json'
    require(database.is_file() and database.stat().st_size > 0, 'empty command inventory')
    graphs['database'] = digest(database)
    return graphs


def ctest_report(path, suite):
    cases = list(ET.parse(path).iter('testcase'))
    names = sorted(case.attrib['name'] for case in cases)
    require(names and len(names) == len(set(names)), 'missing or duplicate tests')
    if suite == 'stxlib':
        require(names == sorted(LIB_TESTS), 'incomplete STXlib test selection')
    else:
        require(set(STX_REQUIRED).issubset(names), 'required package tests absent')
    for case in cases:
        require(case.get('status') == 'run' and not any(case.find(key) is not None
                for key in ('failure', 'skipped', 'error')), 'test did not pass')
    return names


def exercise(trial, suite):
    if suite != 'gui_forms':
        report = trial.record / 'tests.xml'
        command = ['ctest', '--test-dir', trial.tree, '--output-junit', report,
                   '--timeout', '300', '--output-on-failure', '--no-tests=error']
        if suite == 'stxlib':
            command.extend(('-R', '^(' + '|'.join(LIB_TESTS) + ')$'))
        trial.run('ctest', command)
        return ctest_report(report, suite)
    binary = trial.tree / 'gui_forms_form_compiler'
    fixture = trial.root / 'src/gui_forms/examples/reference/forms/owned_events.form'
    generated = trial.work / 'owned_events_form.hpp'
    args = [binary, fixture, '--class', 'ExampleWindow', '--namespace', 'reference',
            '--derived', '--output', generated]
    schema = trial.work / 'schema.json'
    trial.run('generate', args)
    current = generated.read_bytes()
    require(b'ExampleWindow' in current and b'example.run' in current, 'incorrect form header')
    trial.run('check', [*args, '--check'])
    stale = current + b'\n'
    generated.write_bytes(stale)
    diagnostic = trial.run('stale', [*args, '--check'], expected=1)
    require(b'stale' in diagnostic.read_bytes() and generated.read_bytes() == stale,
            'incorrect stale output behavior')
    trial.run('regenerate', args)
    require(generated.read_bytes() == current, 'unstable generated header')
    trial.run('schema', [binary, '--schema', '--output', schema])
    require(bool(json.loads(schema.read_bytes())), 'empty generated schema')
    trial.run('check-schema', [binary, '--schema', '--output', schema, '--check'])
    return ['generate', 'check', 'stale', 'regenerate', 'schema', 'check-schema']


def outputs(work, suite):
    # Include every object, library, compiler module and linked program from
    # the primary tree and nested producers. Configure probes and generated
    # build scripts can include time/nonce fields. They are kept out of the
    # product inventory. GUI.Forms' literal probe is a required program object.
    results = {}
    counts = {}
    tree = work / 'build'
    logs = list(tree.rglob('.ninja_log'))
    require(logs, 'no Ninja records')
    required = set()
    for log in logs:
        for line in log.read_text().splitlines()[1:]:
            fields = line.split('\t')
            require(len(fields) == 5, 'invalid Ninja record')
            path = log.parent / fields[3]
            if path.suffix in ('.o', '.a', '.dylib', '.so', '.pch', '.pcm'):
                require(path.resolve().is_relative_to(tree) and path.is_file(), 'missing linked input')
                required.add(path.resolve())
    for path in work.rglob('*'):
        name = path.relative_to(work)
        if 'CMakeScratch' in name.parts or 'CompilerIdCXX' in name.parts or 'CompilerIdC' in name.parts:
            continue
        if path.is_symlink():
            if path.suffix in ('.dylib', '.so'):
                require(path.resolve(strict=True).is_relative_to(tree), 'foreign library link')
                results[str(name)] = {'link': os.readlink(path)}
            continue
        if not path.is_file():
            continue
        if path.suffix in ('.o', '.a', '.so', '.dylib', '.pch', '.pcm'):
            kind = path.suffix[1:]
        elif path.parent == work and path.name in ('owned_events_form.hpp', 'schema.json'):
            kind = 'product'
        elif path.name in ('isa-workload-contract.raw', 'isa-workload-contract-highp.raw'):
            kind = 'pixels'
        elif not path.suffix and path.stat().st_mode & 0o111:
            with path.open('rb') as stream:
                if stream.read(4) != b'\xcf\xfa\xed\xfe':
                    continue
            kind = 'program'
        else:
            continue
        require(path.stat().st_size > 0, f'empty product {name}')
        required.discard(path)
        results[str(name)] = dict(sha256=digest(path), bytes=path.stat().st_size,
                                  mode=stat.S_IMODE(path.stat().st_mode))
        counts[kind] = counts.get(kind, 0) + 1
    require(not required and all(counts.get(kind) for kind in ('o', 'a', 'program')),
            'missing native product class or unmatched output')
    if suite == 'gui_forms':
        require(counts.get('product') == 2 and any('gui_forms_localizable.' in key for key in results)
                and 'build/gui_forms_form_compiler' in results, 'missing GUI.Forms products')
    elif suite == 'stx':
        require(counts.get('pixels') == 2, 'missing STX raster corpus products')
        for tool in ('stx_svg_pack', 'stx_fontpack_tool', 'stx_vorbis_decode'):
            require(any(Path(key).name == tool for key in results), 'missing tool ' + tool)
    else:
        require(any(Path(key).name == 'libstxlib_state.dylib' for key in results)
                and counts.get('program', 0) >= len(LIB_TESTS), 'incomplete STXlib outputs')
    return results, counts


def compare(sides):
    left, right = sides
    changed = {}
    for category in ('graphs', 'products', 'tests'):
        a, b = left[category], right[category]
        if a != b:
            if isinstance(a, list):
                changed[category] = sorted(set(a) ^ set(b))
            else:
                changed[category] = sorted(name for name in set(a) | set(b) if a.get(name) != b.get(name))
    return changed


def paired(args):
    require(platform.system() == 'Darwin' and platform.machine() == 'arm64', 'M4 worker only')
    suite = args.suite
    inputs = args.inputs.resolve(strict=True)
    control = args.control.resolve(strict=True)
    candidate = args.candidate.resolve(strict=True)
    sdk = args.sdk.resolve(strict=True)
    catalog = sdk / 'SDKSettings.json'
    version = read_manifest(catalog)['Version']
    require(version == '15.4', 'expected SDK 15.4')
    require((args.runtime is not None and args.linker is not None) if suite == 'gui_forms'
            else (args.runtime is None and args.linker is None), 'GUI.Forms alone needs --linker and --runtime')
    linker = args.linker.resolve(strict=True) if args.linker else None
    runtime = args.runtime.resolve(strict=True) if args.runtime else None
    drivers = dict(stock=qualified(control, 'stock'), portman=qualified(candidate, 'portman'))
    require(drivers['stock']['sha256'] != drivers['portman']['sha256'] and
            drivers['stock']['resources'] == drivers['portman']['resources'], 'unmatched driver pair')
    root = forge.fresh(args.out, inputs, control, candidate, sdk)
    report = dict(suite=suite, harness=digest(Path(__file__)), sdk=version,
                  sdk_metadata=digest(catalog), resources=drivers['stock']['resources'],
                  revisions={pin.repo: pin.commit for pin in SUITES[suite]},
                  trials=[], passed=False)
    with forge.reservation(args.lock):
        try:
            judge.status(root, 'preparing', suite=suite)
            require(shutil.disk_usage(root).free >= FLOOR + BUDGET, 'low free space')
            base = root / 'src'
            base.mkdir()
            inputs_for(suite, inputs, base)
            source_identity = forge.inventory(base)
            report['sources'] = source_identity
            if suite == 'gui_forms':
                report.update(prepare_sdk(root, control, runtime, linker))
            observations = []
            for role, driver in drivers.items():
                binary = judge.install_driver(root, driver)
                trial = Trial(root, role, binary, sdk)
                targets = configure(trial, suite, sdk, linker)
                graphs = check_graph(trial, suite, targets, sdk, linker)
                trial.run('build', ['ninja', '-C', trial.tree, '-j4', *targets])
                require(graphs == check_graph(trial, suite, targets, sdk, linker), 'graph changed during build')
                tests = exercise(trial, suite)
                products, counts = outputs(trial.work, suite)
                judge.check_driver(root / 'driver', driver)
                require(forge.inventory(base) == source_identity and report['sdk_metadata'] == digest(catalog),
                        'input changed during observation')
                if suite == 'gui_forms':
                    require(digest(linker) == LINKER and forge.inventory(root / 'llvm/include') == report['headers'],
                            'linker or plugin headers changed')
                require(judge.driver_identity(Path(driver['path'])) == driver, 'original compiler changed')
                record = dict(tests=tests, graphs=graphs, products=products)
                observations.append(record)
                manifest = trial.record / 'inventory.json'
                publish(manifest, record)
                peak = max(observed_size(root), trial.peak)
                report['trials'].append(dict(role=role, compiler=driver['sha256'], tests=len(tests),
                                             observed_peak_bytes=peak, by_type=counts, outputs=len(products),
                                             inventory=digest(manifest)))
                # Only this call's private, freshly made working directory is
                # reclaimed. Keep immutable input snapshots until both runs end.
                if role == 'stock':
                    shutil.rmtree(trial.work)
            changes = compare(observations)
            publish(root / 'differences.json', changes)
            report['differences'] = {key: len(value) for key, value in changes.items()}
            require(not changes, 'different downstream graphs, tests or products')
            report['passed'] = True
            publish(root / 'dogfood.json', report)
            # Retain the evidence and private logs only. No caller-owned paths
            # enter this list. A failed comparison retains all available data.
            for name in ('work', 'driver', 'src', 'runtime', 'llvm'):
                item = root / name
                if item.exists():
                    shutil.rmtree(item)
            judge.status(root, 'complete', suite=suite)
            print(json.dumps(report, sort_keys=True))
        except BaseException:
            if not report['passed']:
                publish(root / 'failed.json', report)
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='action', required=True)
    make = sub.add_parser('snapshot')
    make.add_argument('--repos', type=Path, required=True)
    make.add_argument('--out', type=Path, required=True)
    make.add_argument('--suite', choices=SUITES)
    make.set_defaults(run=snapshot)
    run = sub.add_parser('compare')
    run.add_argument('--suite', choices=SUITES, required=True)
    for name in ('inputs', 'control', 'candidate', 'sdk', 'lock', 'out'):
        run.add_argument('--' + name, type=Path, required=True)
    run.add_argument('--linker', type=Path)
    run.add_argument('--runtime', type=Path)
    run.set_defaults(run=paired)
    args = parser.parse_args()
    os.umask(0o077)
    args.run(args)


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, KeyError, ValueError, OSError, tarfile.TarError,
            subprocess.SubprocessError, ET.ParseError) as error:
        sys.exit(f'dogfood: {error}')
