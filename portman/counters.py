#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
r"""Independent compiler-process accounting on the M4, using judge.py controls.

  python3 -B portman/counters.py --source A-src --control AS/tree/bin/clang-23 \
      --candidate BS/tree/bin/clang-23 --out C --lock LOCK

Use the same inputs and lock as judge.py compare, with a fresh output.
Trial 0 is ordinary stock. Trials 1–4 run A B B A under count_driver.
Use --stop-after 0 through 3 to pause and --resume with identical inputs.
Only counters.json is for publication. ranking.json maps every observation
back to its private Ninja output. The other files include local paths.

Coverage is the direct compiler process per object or PCH. Configure, links,
other tools and descendants are outside that boundary. Any observed descendant
CPU time, missing coverage, mismatched product or foreign activity disqualifies
the run. This program makes no elapsed-time or stall claim.

Eligibility on the 23.1.7 release graph:
  * Same source, resource bytes, SDK, compiler pair, job limit and physical
    paths. Trial zero supplies the required entire uninstrumented inventory.
  * Add only count_driver as the C/C++ compiler launcher. Require unchanged
    arguments and database (allow that prefix), identical instrumented graphs
    and 2,881 objects plus five PCHs under all five complete builds.
  * Every selected action, logged output, product and fresh counter must
    agree by output path. Absolute/relative Ninja aliases of one action
    must share times and signature. Reject duplicates, unrelated sidecars,
    stale, malformed or empty counters, and changed products including links.
  * Require the shared lock, clean activity samples, no descendant CPU ticks,
    and all four instrumented runs. Any failed trial preserves the workspace.
    An incomplete trial cannot be resumed. Only a complete series issues the
    report. Rankings use sums over two runs per driver, sorted by instruction
    change. A unit's or library's share is relative to total stock work.
"""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import subprocess
import sys

import forge
import judge
from forge import digest, publish, read_manifest, require
from judge import JOBS, TARGETS

NATIVE = Path(__file__).resolve().parents[1] / 'bootstrap/tools/count_driver.cpp'
NATIVE_SHA = 'de9169d79df22eb46a1145e41b379fad011ccc632654c4cd08ada67507d73d27'
EXPECTED = {'.o': 2881, '.pch': 5}
FIELDS = ('pid', 'instructions', 'cycles', 'user_ticks', 'system_ticks',
          'child_user_ticks', 'child_system_ticks', 'runnable_ticks')
PUBLIC = ('instructions', 'cycles')
FILE = re.compile(rb'[1-9][0-9]{0,9}(?: (?:0|[1-9][0-9]{0,19})){7}\n')
MAXIMUM = (1 << 64) - 1
ENV = ('PATH', 'HOME', 'USER', 'LOGNAME', 'SHELL', 'CC', 'CXX', 'TMPDIR',
       'SOURCE_DATE_EPOCH', 'ZERO_AR_DATE', 'NINJA_STATUS', 'PYTHONDONTWRITEBYTECODE',
       'TZ', 'LC_ALL', 'DEVELOPER_DIR')


def path_key(tree, raw):
    name = Path(raw)
    if name.is_absolute():
        name = name.relative_to(tree)
    require(name.parts and '..' not in name.parts, 'external or empty output')
    return name.as_posix()


def job_log(tree):
    """Permit the absolute and relative spellings of one logged edge only."""
    records = {}
    forms = set()
    lines = (tree / '.ninja_log').read_bytes().splitlines()
    require(lines and lines[0].startswith(b'# ninja log v'), 'invalid Ninja log')
    for line in lines[1:]:
        start, end, stamp, output, signature = line.split(b'\t')
        raw = os.fsdecode(output)
        if Path(raw).suffix not in EXPECTED:
            continue
        key = path_key(tree, raw)
        require(0 <= int(start) <= int(end) and stamp and signature, 'invalid build record')
        form = (key, Path(raw).is_absolute())
        require(form not in forms, f'repeated compile: {key}')
        forms.add(form)
        record = (start, end, stamp, signature)
        require(records.setdefault(key, record) == record, f'conflicting alias: {key}')
    return set(records)


def checked_coverage(keys):
    counts = dict(Counter(Path(key).suffix for key in keys))
    require(counts == EXPECTED, f'unexpected compiler workload: {counts}')


def compare_graph(reference, measured, tree, launcher, driver):
    """Each changed command must be exactly one original compile with a prefix."""
    before, after = reference.splitlines(), measured.splitlines()
    require(len(before) == len(after), 'Ninja command count changed')
    tools = {str(driver / name) for name in ('clang', 'clang++')}
    jobs = {}
    for plain, counted in zip(before, after):
        if plain == counted:
            continue
        original = shlex.split(os.fsdecode(plain))
        args = shlex.split(os.fsdecode(counted))
        require(counted.endswith(plain) and original and original[0] in tools and
                args == [str(launcher), *original],
                'changed command or unexpected compiler')
        require(original.count('-o') == 1 and '-c' in original and
                original.index('-o') + 1 < len(original), 'invalid compiler action')
        key = path_key(tree, original[original.index('-o') + 1])
        require(Path(key).suffix in EXPECTED and key not in jobs,
                f'duplicate or unknown compiler output: {key}')
        jobs[key] = original
    checked_coverage(jobs)
    return jobs


def database_files(database, tree, keys):
    # compile_commands includes many CMake targets the selected graph never
    # builds. Only the outputs that actually occur in that graph are joined.
    sources = {}
    for item in database:
        key = path_key(tree, item['output'])
        if key not in keys:
            continue
        require(key not in sources and Path(item['directory']) == tree,
                f'ambiguous or unexpected compilation directory: {key}')
        src = Path(item['file'])
        sources[key] = str(src if src.is_absolute() else tree / src)
    require(sources.keys() == keys, 'compilation database misses selected outputs')
    return sources


def compare_database(reference, measured, launcher):
    """Some CMake versions expose launchers in compile_commands, others omit them."""
    require(len(reference) == len(measured), 'database size changed')
    for original, counted in zip(reference, measured):
        if original == counted:
            continue
        plain = original['command']
        command = counted['command']
        require(dict(counted, command=plain) == original and command.endswith(plain) and
                shlex.split(command) == [str(launcher), *shlex.split(plain)],
                'unexpected compilation database change')


def read_record(path, earliest):
    meta = path.lstat()
    require(stat.S_ISREG(meta.st_mode) and meta.st_nlink == 1 and
            meta.st_mtime_ns >= earliest and 0 < meta.st_size <= 160,
            f'stale or invalid counter: {path}')
    data = path.read_bytes()
    require(FILE.fullmatch(data), f'malformed counter: {path}')
    row = dict(zip(FIELDS, map(int, data.split()), strict=True))
    require(row['pid'] <= 2**31 - 1 and max(row.values()) <= MAXIMUM
            and row['instructions'] and row['cycles'], f'out-of-range counter: {path}')
    return row


def reconcile(tree, jobs, manifest, earliest):
    keys = set(jobs)
    require(job_log(tree) == keys, 'Ninja compilation records differ from planned actions')
    require({key for key in manifest if Path(key).suffix in EXPECTED} == keys,
            'product inventory differs from planned actions')
    sidecars = {path.relative_to(tree).as_posix() for path in tree.rglob('*.counter')}
    require(sidecars == {key + '.counter' for key in keys}, 'missing or unclaimed counter')
    seen = set()
    rows = {}
    for key in sorted(keys):
        target = tree / key
        require(manifest[key]['kind'] == 'file' and target.resolve(strict=True) == target,
                'compiler product is not a regular file inside the tree')
        sidecar = tree / (key + '.counter')
        row = read_record(sidecar, max(earliest, target.stat().st_mtime_ns))
        # The OS can reuse a PID. Equal PIDs alone cannot identify a process.
        fingerprint = tuple(row.values())
        require(fingerprint not in seen, 'duplicated process record')
        seen.add(fingerprint)
        rows[key] = row
    return rows


def totals(rows):
    result = {}
    for label, extension in (('objects', '.o'), ('pch', '.pch'), ('all', None)):
        counts = Counter()
        for key, row in rows.items():
            if extension and Path(key).suffix != extension:
                continue
            counts['jobs'] += 1
            for field in FIELDS[1:]:
                counts[field] += row[field]
            counts['jobs_with_child_time'] += int(bool(row['child_user_ticks'] or row['child_system_ticks']))
        result[label] = dict(counts)
    return result


def comparison(results):
    # Two observations of each driver. Keep the pairs separate and aggregate
    # raw counts before division, so a tiny unit cannot dominate the result.
    a, b, b2, a2 = results
    control = a + a2
    candidate = b + b2
    require(min(results) > 0, 'incomplete comparison')
    return dict(control_sum=control, candidate_sum=candidate, delta=candidate - control,
                change_pct=100 * (candidate - control) / control,
                pair_change_pct=[100 * (b - a) / a, 100 * (b2 - a2) / a2])


def source_label(name, source):
    path = Path(name).resolve()
    if path.is_relative_to(source):
        rel = path.relative_to(source).as_posix()
        if re.fullmatch(r'(?:clang|llvm|lld|third-party|libc|compiler-rt)/[a-zA-Z0-9_+./-]+', rel):
            return rel
    return 'generated'


def library(key):
    match = re.search(r'(?:^|/)CMakeFiles/((?:obj\.)?(?:clang|LLVM|llvm|llc|lld)[A-Za-z0-9_-]*)\.dir/', key)
    return match.group(1) if match else 'other'


def ranking(sets, sources, source):
    require(len(sets) == 4 and all(rows.keys() == sources.keys() for rows in sets),
            'inconsistent ranking inputs')
    groups = {}
    units = []
    stock = sum(row['instructions'] for rows in (sets[0], sets[3]) for row in rows.values())
    for key, file in sorted(sources.items()):
        group = library(key)
        aggregate = groups.setdefault(group, [Counter() for _ in sets])
        item = dict(output=key, source=source_label(file, source), group=group,
                    id=hashlib.sha256(os.fsencode(key)).hexdigest())
        for field in PUBLIC:
            series = [rows[key][field] for rows in sets]
            for target, value in zip(aggregate, series):
                target[field] += value
            item[field] = comparison(series)
        item['stock_share_pct'] = 100 * item['instructions']['control_sum'] / stock
        units.append(item)
    components = []
    for group, records in sorted(groups.items()):
        item = dict(group=group)
        for field in PUBLIC:
            item[field] = comparison([row[field] for row in records])
        item['stock_share_pct'] = 100 * item['instructions']['control_sum'] / stock
        components.append(item)
    units.sort(key=work_change)
    components.sort(key=work_change)
    return units, components


def work_change(item):
    return item['instructions']['delta']


def leaders(units, direction):
    selected = []
    sequence = units if direction < 0 else reversed(units)
    for item in sequence:
        if direction * work_change(item) <= 0:
            break
        public = dict(item)
        del public['output']
        selected.append(public)
        if len(selected) == 20:
            break
    return selected


def results(spec, pin, rows, jobs, sources):
    require(''.join(row['role'] for row in rows) == 'AABBA', 'incomplete counter experiment')
    measured = rows[1:]
    units, groups = ranking(jobs, sources, Path(spec['path']) / 'src')
    changes = {}
    for scope in ('objects', 'pch', 'all'):
        changes[scope] = {}
        for field in PUBLIC:
            changes[scope][field] = comparison([row['counters'][scope][field] for row in measured])
    report = dict(launcher=pin, source=spec['source']['llvm_sha256'], schedule=spec['schedule'],
                  drivers={k: v['sha256'] for k, v in spec['drivers'].items()},
                  resources=spec['drivers']['B']['resources'], targets=list(TARGETS), parallelism=JOBS,
                  reference=rows[0], trials=measured, measured_change=changes, groups=groups,
                  fewer_instructions=leaders(units, -1), more_instructions=leaders(units, 1),
                  scope='Direct C and C++ compiler processes for object and PCH rules only. '
                        'Linking, descendants and launcher excluded. Core mix is uncontrolled.',
                  coverage='complete')
    return report, units


def environment(binary, temp):
    full = forge.build_environment(binary, temp)
    env = {name: full[name] for name in ENV if name in full}
    env['CLANG_MODULE_CACHE_PATH'] = str(temp / 'modules')
    return env


def launcher_pin(root, spec, resume):
    launcher = root / 'count_driver'
    require(digest(NATIVE) == NATIVE_SHA, 'unexpected counter launcher source')
    if not resume:
        driver = spec['drivers']['A']
        binary = judge.install_driver(root, driver)
        temp = root / 'setup-tmp'
        temp.mkdir()
        forge.run_logged([binary / 'clang++', '-std=c++20', '-O2', '-isysroot', spec['sdk'],
                          NATIVE, '-o', launcher], root, environment(binary, temp), root / 'launcher.log')
        judge.check_driver(root / 'driver', driver)
    require(not launcher.is_symlink() and launcher.is_file() and os.access(launcher, os.X_OK),
            'invalid counter launcher')
    pin = dict(source_sha256=NATIVE_SHA, executable_sha256=digest(launcher), script_sha256=digest(Path(__file__)))
    record = root / 'launcher.json'
    if resume:
        require(read_manifest(record) == pin, 'changed launcher or script')
    else:
        publish(record, pin)
    return launcher, pin


def configure(root, source, binary, env, trial, launcher, previous):
    tree = root / 'tree'
    if not previous:
        command, config = judge.configuration(root, source, binary, None, False, env, trial)
    else:
        require(not os.path.lexists(tree), 'nonempty workspace')
        version = subprocess.check_output([binary / 'clang', '--version'], env=env, text=True)
        require('23.1.7' in version and 'arm64-apple' in version, 'wrong compiler')
        for alias in ('clang', 'clang++'):
            path = subprocess.check_output([binary / alias, '-print-resource-dir'],
                                           cwd=root, env=env, text=True).strip()
            require(Path(path).samefile(binary.parent / judge.RESOURCE), 'wrong resource lookup')
        args = forge.configure_command(source, tree)
        for language in ('C', 'CXX'):
            args.append(f'-DCMAKE_{language}_COMPILER_LAUNCHER={launcher}')
        elapsed = forge.run_logged(args, root, env, trial / 'configure.log')
        data = forge.check_commands(tree, binary, False, None, False)
        graph = subprocess.check_output(['ninja', '-C', tree, '-t', 'commands', *TARGETS],
                                        cwd=root, env=env)
        (trial / 'commands.txt').write_bytes(graph)
        config = dict(commands_sha256=data['sha256'], commands=data['entries'], configure_ns=elapsed,
                      graph_sha256=hashlib.sha256(graph).hexdigest())
        command = ['ninja', '-C', str(tree), '-j', str(JOBS), *TARGETS]
    reference = judge.trial_dir(root, 0)
    database = tree / 'compile_commands.json'
    shutil.copyfile(database, trial / 'compile_commands.json')
    require(not any(tree.rglob('*.counter')), 'pre-existing counter in configured tree')
    if not previous:
        return command, config, {}
    jobs = compare_graph((reference / 'commands.txt').read_bytes(), graph, tree, launcher, binary)
    baseline = read_manifest(reference / 'manifest.json')
    require(set(jobs) == {key for key in baseline if Path(key).suffix in EXPECTED},
            'planned outputs differ from the reference')
    entries = json.loads(database.read_bytes())
    if len(previous) > 1:
        for name in ('graph_sha256', 'commands_sha256'):
            require(config[name] == previous[1][name], 'instrumented commands changed')
    elif config['commands_sha256'] != previous[0]['commands_sha256']:
        compare_database(json.loads((reference / database.name).read_bytes()), entries, launcher)
    return command, config, database_files(entries, tree, set(jobs))


def identity(path):
    meta = path.lstat()
    require(stat.S_ISDIR(meta.st_mode), 'expected a private scratch directory')
    return meta.st_dev, meta.st_ino


def trial_run(root, spec, source, lock, lock_id, launcher, pin, rows):
    index = len(rows)
    role = ('A' + spec['schedule'])[index]
    trial = judge.trial_dir(root, index)
    trial.mkdir()
    judge.status(root, 'preparing', number=index, role=role)
    require(os.path.samestat(lock.stat(), lock_id), 'changed lock')
    require(digest(launcher) == pin['executable_sha256'], 'changed launcher')
    driver = spec['drivers'][role]
    binary = judge.install_driver(root, driver)
    temp = root / 'tmp'
    temp.mkdir()
    tree = root / 'tree'
    command, config, sources = configure(root, source, binary, environment(binary, temp),
                                         trial, launcher, rows)
    ownership = (identity(tree), identity(temp))
    start = dict(number=index, role=role, driver_sha256=driver['sha256'], **config)
    publish(trial / 'start.json', start)
    judge.status(root, 'building', number=index, role=role)
    earliest = (trial / 'start.json').stat().st_mtime_ns
    measured = judge.measure(command, root, trial, environment(binary, temp))
    publish(trial / 'stop.json', measured)
    require(measured['exit'] == 0 and measured['quiet'], 'failed or contaminated build')
    judge.status(root, 'verifying', number=index, role=role)
    judge.check_driver(root / 'driver', driver)
    judge.check_inputs(spec, source, None)
    require(os.path.samestat(lock.stat(), lock_id) and digest(launcher) == pin['executable_sha256'],
            'lock or launcher changed')
    require(digest(tree / 'compile_commands.json') == config['commands_sha256'], 'commands changed')
    require(not forge.profile_warnings(trial / 'build.log')['rejected'], 'unexpected profile diagnostics')
    manifest, entries, logged = judge.product_manifest(tree)
    shutil.copyfile(tree / '.ninja_log', trial / '.ninja_log')
    counts = judge.verify_targets(tree, manifest)
    expected = {key for key in manifest if Path(key).suffix in EXPECTED}
    checked_coverage(expected)
    require(job_log(tree) == expected, 'missing Ninja evidence')
    publish(trial / 'manifest.json', manifest)
    record = dict(**start, entries=entries, logged=logged, by_type=counts,
                  manifest_sha256=digest(trial / 'manifest.json'), samples=measured['samples'],
                  foreign_observations=measured['foreign_observations'], quiet=measured['quiet'])
    if index:
        first = read_manifest(judge.trial_dir(root, 0) / 'manifest.json')
        diff = judge.compare(first, manifest, trial / 'differences.json')
        require(not diff['different'], f'product mismatch: {diff["different"]} outputs')
        jobs = reconcile(tree, sources, manifest, earliest)
        publish(trial / 'jobs.json', jobs)
        record['jobs_sha256'] = digest(trial / 'jobs.json')
        record['counters'] = totals(jobs)
        require(not record['counters']['all']['jobs_with_child_time'],
                'descendant CPU time observed, direct process coverage insufficient')
    else:
        require(not any(tree.rglob('*.counter')), 'counter in direct reference')
    publish(trial / 'result.json', record)
    require((identity(tree), identity(temp)) == ownership, 'workspace ownership changed')
    shutil.rmtree(tree)
    shutil.rmtree(temp)
    publish(trial / 'complete.json', evidence(trial))
    return record


def evidence(trial):
    return {name: digest(trial / name) for name in
            ('start.json', 'stop.json', 'result.json', 'activity.json', 'build.log', '.ninja_log')}


def load_rows(root, spec):
    folders = sorted(root.glob('trial-*'))
    require(len(folders) <= 5 and not any(os.path.lexists(root / name) for name in ('tree', 'tmp')),
            'interrupted or invalid series')
    rows = []
    for index, trial in enumerate(folders):
        require(trial == judge.trial_dir(root, index) and not trial.is_symlink(),
                'missing or unexpected trial')
        require(read_manifest(trial / 'complete.json') == evidence(trial), 'trial evidence changed')
        result = read_manifest(trial / 'result.json')
        role = ('A' + spec['schedule'])[index]
        require(result['number'] == index and result['role'] == role and result['quiet'] and
                result['driver_sha256'] == spec['drivers'][role]['sha256'], 'wrong trial')
        for name, key in (('commands.txt', 'graph_sha256'), ('compile_commands.json', 'commands_sha256'),
                          ('manifest.json', 'manifest_sha256')):
            require(digest(trial / name) == result[key], f'changed {name}')
        if index:
            require(result['manifest_sha256'] == rows[0]['manifest_sha256'], 'changed products')
            require(digest(trial / 'jobs.json') == result['jobs_sha256'], 'counts changed')
        if index > 1:
            for key in ('graph_sha256', 'commands_sha256'):
                require(result[key] == rows[1][key], 'instrumented commands changed')
        rows.append(result)
    return rows


def run(args):
    os.umask(0o077)
    root, lock, spec, source, _ = judge.prepare(args)
    try:
        with judge.quiet_worker(root, lock, args.quiet_seconds) as lock_id:
            rows = load_rows(root, spec) if args.resume else []
            require(len(rows) < 5 and args.stop_after >= len(rows), 'series complete or invalid stop')
            judge.check_inputs(spec, source, None)
            launcher, pin = launcher_pin(root, spec, args.resume)
            while len(rows) <= args.stop_after:
                require(shutil.disk_usage(root).free >= 5 * 2**30, 'insufficient scratch space')
                row = trial_run(root, spec, source, lock, lock_id, launcher, pin, rows)
                rows.append(row)
                judge.status(root, 'recorded', trial=row['number'], role=row['role'])
            if len(rows) != 5:
                judge.status(root, 'paused', completed=len(rows))
                return
            complete = load_rows(root, spec)
            jobs = [read_manifest(judge.trial_dir(root, n) / 'jobs.json') for n in range(1, 5)]
            database = json.loads((judge.trial_dir(root, 0) / 'compile_commands.json').read_bytes())
            sources = database_files(database, root / 'tree', set(jobs[0]))
            public, private = results(spec, pin, complete, jobs, sources)
            publish(root / 'ranking.json', private)
            publish(root / 'counters.json', public)
            judge.status(root, 'complete', trials=5)
    except judge.ABORT as error:
        judge.status(root, 'failed', error=str(error))
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--source', required=True, type=Path)
    parser.add_argument('--control', required=True, type=Path)
    parser.add_argument('--candidate', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--lock', required=True, type=Path)
    parser.add_argument('--quiet-seconds', type=int, default=180)
    parser.add_argument('--stop-after', type=int, choices=range(5), default=4)
    parser.add_argument('--resume', action='store_true')
    parser.set_defaults(action='compare', profile=None, order=False, blocks=1)
    args = parser.parse_args()
    require(args.quiet_seconds >= 0, 'negative quiet interval')
    run(args)


if __name__ == '__main__':
    try:
        main()
    except judge.ERROR as error:
        sys.exit(f'counters: {error}')
