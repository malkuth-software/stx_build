#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Construct Clang3 and its matched controls from pinned, local inputs.

Python 3.11+, CMake, Ninja, Git and tar. Use a fresh output per operation.
Place outputs outside the repository. The manifests are written last. An interrupted
directory is for diagnosis only. Paths, command lines and logs stay private.

  forge.py prepare --archive LLVM.tar.xz --out A --kind stock
  forge.py prepare --archive LLVM.tar.xz --out B --kind portman --stxlib STX
  forge.py build --source B --out B0 --seed-bin BIN --lock LOCK
  forge.py build --source B --out BI --seed-bin BIN --lock LOCK --instrument
  forge.py train --build BI --stxlib STX --out BT --profdata TOOL --lock LOCK
  forge.py build --source B --out B1 --seed-bin BIN --lock LOCK --profile BT

Use the same steps for A. STX is the pinned Git repository or an unprefixed,
uncompressed git archive of STX_REVISION. BIN contains clang and clang++.
Use --service on a candidate to apply the private STXlib child-process fork.
Use --omit NAME once per overlay to withdraw (stem, e.g. 01-pushback).
Placement with --order is a distinct construction experiment. No options here
are implicit defaults for a program that the resulting compiler builds.
"""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import time

PORTMAN = Path(__file__).resolve().parent
sys.path.insert(0, str(PORTMAN.parent / 'bootstrap' / 'tools'))
from rounds import OPTIONS, TARGETS, digest, require

LLVM_ROOT = 'llvm-project-23.1.7.src'
LLVM_DIGEST = 'dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c'
# LLVM 23 includes FindLibcCommonUtils unconditionally. Preserve the runtime
# sources for the test and support targets even with LLVM_ENABLE_RUNTIMES empty.
PROJECTS = ('llvm', 'clang', 'lld', 'cmake', 'third-party', 'libc', 'compiler-rt', 'runtimes')
STX_REVISION = '2707e8038d01bd3ae8883514b607f138d9996a8b'
STX_DIGEST = 'a7eff6ea75e1cc65830a77772e48c36e64202685f730e17024e43c26d0f61588'
ORDER = PORTMAN / 'layout' / 'clang-c3-262144.order'
ORDER_DIGEST = 'f2179e757fe097d86161d5d3dffd552f353740f612699e988c2a9cc43aa866e7'
BASE = ('01-pushback', '02-builtinid', '03-append', '04-emplace', '05-swap',
        '06-annotation', '07-profile')
LAYERS = ('lines', 'locations', 'diagnostics', 'attributes', 'identifiers',
          'layout-widths', 'profiles', 'invalidation')
# Training inputs are disjoint from every translation unit in the judged job.
TRAINING = (
    'src/algorithms/calendar.cpp', 'src/algorithms/case_folding.cpp',
    'src/algorithms/frozen_map.cpp', 'src/algorithms/hash_map.cpp',
    'src/algorithms/ordered_map.cpp', 'src/algorithms/numeric_text.cpp',
    'src/algorithms/json/document.cpp', 'src/algorithms/json/tape_reader.cpp',
    'src/algorithms/json/writer.cpp', 'src/algorithms/markdown/inlines.cpp',
    'src/algorithms/glyphs/font_truetype.cpp', 'src/algorithms/settings.cpp',
    'tests/frozen_map_tests.cpp', 'tests/hash_map_tests.cpp',
    'tests/ordered_map_tests.cpp', 'tests/json_tests.cpp')
TRAIN_FLAGS = ('-std=c++20', '-Iinclude', '-Isrc', '-DNDEBUG', '-O3')


def read_manifest(path):
    require(path.stat().st_size <= 16 * 1024 * 1024, f'oversized manifest: {path}')
    return json.loads(path.read_bytes())


def publish(path, value):
    temp = path.with_suffix('.pending')
    with temp.open('x', encoding='utf-8') as stream:
        json.dump(value, stream, indent=2, sort_keys=True)
        stream.write('\n')
    temp.rename(path)


def inventory(root):
    """Hash every file in lexical byte order. Link text and mode are observable."""
    require(root.is_dir() and not root.is_symlink(), f'expected directory: {root}')
    entries = []
    for directory, children, files in os.walk(root, onerror=walk_error):
        for child in children:
            if (Path(directory) / child).is_symlink():
                files.append(child)
        for filename in files:
            entries.append(os.fsencode(os.path.relpath(os.path.join(directory, filename), root)))
    h = hashlib.sha256()
    for name in sorted(entries):
        path = root / os.fsdecode(name)
        mode = path.lstat().st_mode
        h.update(name + b'\0')
        if stat.S_ISLNK(mode):
            h.update(b'L' + hashlib.sha256(os.fsencode(os.readlink(path))).digest())
        else:
            require(stat.S_ISREG(mode), f'unexpected file kind: {path}')
            h.update(bytes([bool(mode & 0o111)]) + bytes.fromhex(digest(path)))
    return h.hexdigest()


def walk_error(error):
    raise error


def fresh(path, *inputs):
    """Reserve a new output, outside every supplied input and the product repo."""
    target = path.absolute()
    for other in (*inputs, PORTMAN.parent):
        require(not target.resolve().is_relative_to(other.resolve()),
                f'output inside input: {other}')
    target.mkdir(parents=True)
    return target.resolve()


def stx_snapshot(source, output):
    """Only regular members are present at this pin. Ignore tar metadata."""
    archive = source.resolve(strict=True)
    if archive.is_dir():
        archive = output.parent / 'stxlib.tar'
        subprocess.run(['git', '-C', source, 'archive', '--format=tar', '-o',
                        archive, STX_REVISION], check=True)
    output.mkdir()
    with tarfile.open(archive, 'r:') as stream:
        count = total = 0
        for member in stream:
            name = Path(member.name)
            require(not name.is_absolute() and '..' not in name.parts and name.parts,
                    f'unsafe STXlib member: {name}')
            if member.isdir():
                continue
            count += 1
            total += member.size
            require(member.isreg() and count <= 3718 and 0 <= member.size
                    and total <= 256 * 1024 * 1024, f'invalid STXlib member: {name}')
            dest = output / name
            dest.parent.mkdir(exist_ok=True, parents=True)
            with stream.extractfile(member) as body, dest.open('xb') as out:
                shutil.copyfileobj(body, out)
            dest.chmod(0o755 if member.mode & 0o111 else 0o644)
    require(inventory(output) == STX_DIGEST, 'wrong STXlib source revision')


def overlay(root, patch):
    """Git checks context, refuses unsafe paths and applies all hunks or none."""
    root = root.resolve(strict=True)
    data = patch.read_bytes()
    env = {key: value for key, value in os.environ.items() if not key.startswith('GIT_')}
    env['GIT_CEILING_DIRECTORIES'] = str(root.parent)
    git = ['git', 'apply', '--whitespace=nowarn']
    names = subprocess.check_output([*git, '--numstat', '-z'], input=data, cwd=root,
                                    env=env).split(b'\0')[:-1]
    require(names, f'empty overlay: {patch}')
    before = {}
    for row in names:
        name = os.fsdecode(row.split(b'\t', 2)[2])
        path = root / name
        require(path.resolve().is_relative_to(root) and path.is_file()
                and not path.is_symlink(), f'expected an existing source file: {name}')
        before[name] = digest(path)
    subprocess.run(git, cwd=root, env=env, input=data, check=True)
    after = {name: digest(root / name) for name in before}
    require(all(before[name] != after[name] for name in before), f'no change: {patch}')
    return dict(name=patch.name, sha256=hashlib.sha256(data).hexdigest(),
                before=before, after=after)


def prepare(args):
    archive = args.archive.resolve(strict=True)
    require(digest(archive) == LLVM_DIGEST, 'wrong LLVM 23.1.7 archive')
    candidate = args.kind == 'portman'
    require(candidate == bool(args.stxlib), 'supply STXlib exactly for Portman')
    require(candidate or not (args.omit or args.service), 'stock takes no changes')
    inputs = [archive]
    if candidate:
        inputs.append(args.stxlib)
    out = fresh(args.out, *inputs)
    src = out / 'src'
    src.mkdir()
    # The archive digest above covers all member names and link targets.
    subprocess.run(['tar', '-xf', archive, '--strip-components', '1', '-C', src,
                    *(f'{LLVM_ROOT}/{name}' for name in PROJECTS)], check=True)
    require(all((src / name).is_dir() for name in PROJECTS), 'missing LLVM project')
    record = dict(kind=args.kind, archive=LLVM_DIGEST, projects=PROJECTS, patches=[])
    if candidate:
        stx = out / 'stxlib'
        stx_snapshot(args.stxlib, stx)
        if args.service:
            record['service'] = overlay(stx, PORTMAN / 'forks' / 'children.patch')
        added = PORTMAN / 'stxlib'
        require(added.is_dir(), 'missing STXlib additions')
        files = {}
        for path in sorted(added.rglob('*')):
            require(not path.is_symlink(), 'STXlib addition cannot be a link')
            if path.is_file():
                name = path.relative_to(added)
                dest = stx / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                with path.open('rb') as body, dest.open('xb') as target:
                    shutil.copyfileobj(body, target)
                files[str(name)] = digest(dest)
        require(files, 'empty STXlib additions')
        record.update(stxlib=STX_REVISION, additions=files, stxlib_sha256=inventory(stx))
        for layer in (*BASE, *LAYERS):
            if layer in args.omit:
                continue
            directory = PORTMAN / 'overlays'
            if layer in BASE:
                directory = directory / 'base'
            record['patches'].append(overlay(src, directory / (layer + '.patch')))
        require(record['patches'], 'empty Portman selection')
    record['llvm_sha256'] = inventory(src)
    publish(out / 'source.json', record)
    print('prepared', args.kind, out, record['llvm_sha256'], flush=True)


def build_environment(seed_bin: Path, temp: Path) -> dict:
    """Keep the recipe's compiler and CMake decisions out of target jobs."""
    env = dict(os.environ)
    for key in tuple(env):
        if key.startswith(('STX_', 'CCACHE_', 'CMAKE_', 'DYLD_')) or key in (
                'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'CPATH', 'CPLUS_INCLUDE_PATH',
                'C_INCLUDE_PATH', 'LIBRARY_PATH', 'SDKROOT', 'MACOSX_DEPLOYMENT_TARGET',
                'LLVM_PROFILE_FILE', 'ARCHFLAGS', 'CCC_OVERRIDE_OPTIONS'):
            del env[key]
    env.update(CC=str(seed_bin / 'clang'), CXX=str(seed_bin / 'clang++'),
               TMPDIR=str(temp), SOURCE_DATE_EPOCH='1767225600', ZERO_AR_DATE='1',
               NINJA_STATUS='[%f/%t %e] ', PYTHONDONTWRITEBYTECODE='1', TZ='UTC', LC_ALL='C')
    return env


def configure_command(source: Path, tree: Path, *, instrument=False, profile=None,
                      order=False) -> list[str]:
    """Only construction paths supply instrument, profile or order."""
    options = list(OPTIONS)
    require(not (instrument and profile), 'choose either instrumentation or profile use')
    if (source / 'stxlib').is_dir():
        options.append(f'-DPORTMAN_STXLIB_ROOT={source / "stxlib"}')
    if instrument:
        options.append('-DLLVM_BUILD_INSTRUMENTED=IR')
    if profile:
        options.append(f'-DLLVM_PROFDATA_FILE={profile}')
    if order:
        require(digest(ORDER) == ORDER_DIGEST, 'changed placement order')
        options.append(f'-DCLANG_ORDER_FILE={ORDER}')
    return ['cmake', '-G', 'Ninja', '-S', str(source / 'src' / 'llvm'),
            '-B', str(tree), *options]


@contextmanager
def reservation(path):
    """Never replace or release another operation's reservation."""
    with path.open('x') as owner:
        owner.write(f'Portman construction pid={os.getpid()}\n')
        owner.flush()
        try:
            yield
        finally:
            if os.path.samestat(os.fstat(owner.fileno()), path.lstat()):
                path.unlink()


def run_logged(command, cwd, env, log):
    print('starting', log, flush=True)
    start = time.monotonic_ns()
    with log.open('xb') as stream:
        result = subprocess.run(command, cwd=cwd, env=env, stdout=stream,
                                stderr=subprocess.STDOUT)
    require(result.returncode == 0, f'{command[0]} exited {result.returncode}, see {log}')
    elapsed = time.monotonic_ns() - start
    print('finished', log.name, round(elapsed / 1e9, 3), 's', flush=True)
    return elapsed


def validated_source(root):
    record = read_manifest(root / 'source.json')
    require(record['archive'] == LLVM_DIGEST and record['projects'] == list(PROJECTS),
            'incorrect LLVM pin or project set')
    require(record['kind'] in ('stock', 'portman'), 'unknown source kind')
    if record['kind'] == 'stock':
        require(not record['patches'] and not (root / 'stxlib').exists(), 'not stock')
    else:
        require(record['stxlib'] == STX_REVISION and record['patches']
                and record['stxlib_sha256'] == inventory(root / 'stxlib'),
                'the selected STXlib tree changed after preparation')
    require(record['llvm_sha256'] == inventory(root / 'src'),
            'the LLVM tree changed after preparation')
    return record


def training_inputs():
    return dict(stxlib_sha256=STX_DIGEST, units=list(TRAINING), flags=list(TRAIN_FLAGS),
                passes=['syntax', 'object'])


def matched_profile(folder, source):
    record = read_manifest(folder / 'training.json')
    profile = folder / 'clang.profdata'
    require(record['source'] == source, 'profile built for a different source selection')
    require(record['corpus'] == training_inputs(), 'different profile training workload')
    require(digest(profile) == record['profile_sha256'], 'changed training profile')
    return profile


def check_commands(tree, seed_bin, instrument, profile, order):
    cache = (tree / 'CMakeCache.txt').read_text().splitlines()
    for language, alias in (('C', 'clang'), ('CXX', 'clang++')):
        key = f'CMAKE_{language}_COMPILER:'
        values = [entry.split('=', 1)[1] for entry in cache if entry.startswith(key)]
        require(len(values) == 1 and Path(values[0]).samefile(seed_bin / alias),
                f'CMake chose a different {language} compiler')
    database = tree / 'compile_commands.json'
    rows = json.loads(database.read_bytes())
    require(len(rows) > 1000 and not any('ccache ' in row['command'] for row in rows),
            'unexpected compilation database')
    sample = [row['command'] for row in rows
              if row['file'].endswith('/clang/lib/Basic/SourceManager.cpp')]
    require(sample, 'missing clangBasic in compilation database')
    for command in sample:
        require(('-fprofile-generate' in command) == instrument,
                'wrong instrumentation mode in clangBasic')
        require(('-fprofile-instr-use=' in command) == bool(profile)
                and (not profile or str(profile) in command), 'wrong profile in clangBasic')
    if order:
        commands = subprocess.check_output(['ninja', '-C', tree, '-t', 'commands', 'clang'])
        require(os.fsencode(ORDER) in commands, 'linker rejected the placement order')
    return dict(sha256=digest(database), entries=len(rows))


def profile_warnings(log):
    # Do not match a printed compiler command or the diagnostic category
    # alone. The same build can contain auxiliary tools outside training.
    issues = dict(untrained_tools=[], rejected=[])
    with log.open('r', errors='replace') as lines:
        for line in lines:
            if re.search(r'LLVM Profile (?:Error|Warning)', line, re.I):
                issues['rejected'].append(line.rstrip())
                continue
            if not re.search(r'(?:warning|error): ', line, re.I):
                continue
            if re.search(r'count discarded|hash mismatch|profile data may be out of date|'
                         r'profile-instr-out-of-date|malformed .*profile', line, re.I):
                issues['rejected'].append(line.rstrip())
            elif re.search(r'profile data may be incomplete|no profile data available|'
                           r'profile-instr-(missing|unprofiled)', line, re.I):
                tool = re.search(r'/(?:lld/|llvm/tools/llc/|(?:llvm|clang)/utils/TableGen/)', line)
                category = 'untrained_tools' if tool else 'rejected'
                issues[category].append(line.rstrip())
    return issues


def build(args):
    root = args.source.resolve(strict=True)
    seed_bin = args.seed_bin.resolve(strict=True)
    source = validated_source(root)
    profile = matched_profile(args.profile.resolve(strict=True), source) if args.profile else None
    require(not (args.instrument and args.order), 'placement is a separate experiment')
    out = fresh(args.out, root, seed_bin)
    tree = out / 'tree'
    temp = out / 'tmp'
    temp.mkdir()
    env = build_environment(seed_bin, temp)
    command = configure_command(root, tree, instrument=args.instrument, profile=profile, order=args.order)
    targets = ['ninja', '-C', str(tree), '-j', str(args.jobs), *TARGETS]
    with reservation(args.lock):
        version = subprocess.check_output([env['CC'], '--version'], env=env, text=True)
        require('23.1.7' in version, 'unexpected seed compiler')
        drivers = {name: digest(seed_bin / name) for name in ('clang', 'clang++')}
        options = dict(instrument=args.instrument,
                       profile_sha256=digest(profile) if profile else None,
                       order_sha256=ORDER_DIGEST if args.order else None)
        meta = dict(source=source, seed=drivers, version=version, options=options,
                    configure=command, ninja=targets)
        publish(out / 'plan.json', meta)
        meta['configure_ns'] = run_logged(command, out, env, out / 'configure.log')
        meta['commands'] = check_commands(tree, seed_bin, args.instrument, profile, args.order)
        meta['build_ns'] = run_logged(targets, out, env, out / 'build.log')
        warnings = profile_warnings(out / 'build.log')
        publish(out / 'profile-warnings.json', warnings)
        require(not warnings['rejected'], f'profile warnings, see {out / "profile-warnings.json"}')
        meta['untrained_tool_warnings'] = len(warnings['untrained_tools'])
        require(all(digest(seed_bin / name) == value for name, value in drivers.items()),
                'seed changed during build')
        if profile:
            require(digest(profile) == options['profile_sha256'], 'profile changed during build')
        if args.order:
            require(digest(ORDER) == ORDER_DIGEST, 'placement order changed during build')
        products = {name: digest(tree / 'bin' / name) for name in ('clang-23', 'llc', 'lld')}
        for alias in ('clang', 'clang++'):
            require((tree / 'bin' / alias).samefile(tree / 'bin' / 'clang-23'),
                    f'wrong driver alias: {alias}')
        require((tree / 'lib/clang/23/include/stddef.h').is_file(), 'missing resource headers')
        meta['products'] = products
        publish(out / 'build.json', meta)
    print('built', out, products['clang-23'], flush=True)


def train(args):
    tool = args.profdata.resolve(strict=True)
    build_dir = args.build.resolve(strict=True)
    baked = read_manifest(build_dir / 'build.json')
    require(baked['options']['instrument'], 'training requires an instrumented build')
    driver = build_dir / 'tree/bin/clang++'
    require(digest(driver) == baked['products']['clang-23'], 'wrong training compiler')
    out = fresh(args.out, args.stxlib, build_dir)
    corpus = out / 'corpus'
    stx_snapshot(args.stxlib, corpus)
    raw = out / 'raw'
    raw.mkdir()
    temp = out / 'tmp'
    temp.mkdir()
    env = build_environment(driver.parent, temp)
    # A unique empty directory and one merged raw file per compiler signature
    # exclude counters collected while generating the compiler's own tables.
    env['LLVM_PROFILE_FILE'] = str(raw / '%m.profraw')
    inputs = training_inputs()
    jobs = []
    with reservation(args.lock):
        version = subprocess.check_output([tool, '--version'], text=True, env=env)
        require('23.1.7' in version, 'unexpected llvm-profdata version')
        for mode in inputs['passes']:
            for index, unit in enumerate(TRAINING):
                stem = f'{mode}-{index:02d}'
                output = out / (stem + '.o')
                flags = ['-fsyntax-only'] if mode == 'syntax' else ['-c', '-o', str(output)]
                command = [str(driver), *TRAIN_FLAGS, *flags, unit]
                log = out / (stem + '.log')
                elapsed = run_logged(command, corpus, env, log)
                require(not profile_warnings(log)['rejected'], f'training profile write failed, see {log}')
                job = dict(command=command, ns=elapsed, input_sha256=digest(corpus / unit))
                if mode == 'object':
                    require(output.stat().st_size > 0, f'missing object: {unit}')
                    job['object_sha256'] = digest(output)
                jobs.append(job)
        require(digest(driver) == baked['products']['clang-23'], 'training driver changed')
        streams = sorted(raw.glob('*.profraw'))
        require(streams and all(p.stat().st_size for p in streams), 'no usable raw counters')
        profile = out / 'clang.profdata'
        merge = [str(tool), 'merge', '--failure-mode=any', '-o', str(profile),
                 *map(str, streams)]
        run_logged(merge, out, env, out / 'merge.log')
        require((out / 'merge.log').stat().st_size == 0, 'unexpected profile merge diagnostics')
        summary = subprocess.check_output([tool, 'show', profile], env=env, text=True)
        require('Instrumentation level: IR' in summary
                and re.search(r'Maximum function count:\s*[1-9]', summary),
                f'empty or incompatible profile: {summary[:500]}')
        publish(out / 'training.json', dict(
            source=baked['source'], driver=baked['products']['clang-23'],
            corpus=inputs, jobs=jobs, profdata_tool=digest(tool), merge=merge,
            raw={path.name: digest(path) for path in streams},
            summary=summary, profile_sha256=digest(profile)))
    print('trained', out, digest(profile), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, dest='action')
    prep = commands.add_parser('prepare')
    prep.set_defaults(run=prepare)
    prep.add_argument('--archive', required=True, type=Path)
    prep.add_argument('--kind', choices=('stock', 'portman'), required=True)
    prep.add_argument('--stxlib', type=Path)
    prep.add_argument('--omit', action='append', default=[], choices=(*BASE, *LAYERS))
    prep.add_argument('--service', action='store_true', help='include the R8 child-process fork')
    make = commands.add_parser('build')
    make.set_defaults(run=build)
    make.add_argument('--source', required=True, type=Path)
    make.add_argument('--seed-bin', required=True, type=Path)
    make.add_argument('--jobs', type=int, default=4, choices=range(1, 11))
    make.add_argument('--order', action='store_true')
    mode = make.add_mutually_exclusive_group()
    mode.add_argument('--instrument', action='store_true')
    mode.add_argument('--profile', type=Path, help='completed training directory')
    learn = commands.add_parser('train')
    learn.set_defaults(run=train)
    learn.add_argument('--build', required=True, type=Path)
    learn.add_argument('--stxlib', required=True, type=Path)
    learn.add_argument('--profdata', required=True, type=Path)
    for command in (prep, make, learn):
        command.add_argument('--out', required=True, type=Path)
    for command in (make, learn):
        command.add_argument('--lock', required=True, type=Path)
    args = parser.parse_args()
    args.run(args)


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, OSError, ValueError, KeyError, subprocess.CalledProcessError,
            tarfile.TarError) as error:
        sys.exit(f'forge: {error}')
