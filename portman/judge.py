#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Portman compiler qualification on the isolated macOS ARM64 build worker.

Use *forge prepare* roots, not build directories, for --source. Driver inputs
have bin/clang-23 and the corresponding lib/clang/23 directory in one prefix.
Use a short new --out outside the repository and every input. Examples:

  judge.py self --source B --candidate B0/tree/bin/clang-23 --out BS --lock LOCK
  judge.py self --source A --candidate A0/tree/bin/clang-23 --out AS --lock LOCK
  judge.py compare --source A --control AS/tree/bin/clang-23 \
      --candidate BS/tree/bin/clang-23 --out AB --lock LOCK

Self can take --profile TRAINING_DIR and --order for construction only.
The second self build remains under OUT/tree. Compare takes --blocks 2 by
default (ABBA, BAAB). It compares the exact two supplied drivers. Identify
their construction separately before attributing a difference to a change.

Only qualification.json is for publication. All logs and trial metadata are
private. Use --stop-after N to stop between trials, then --resume with the
same inputs. A failed or interrupted trial stays for diagnosis. Start a new
series rather than replacing it. Exit 1 indicates a failure, 2 a complete
comparison without a qualifying win, 0 a win, fixed point or requested stop.
"""
from __future__ import annotations

import argparse
from collections import Counter
from contextlib import contextmanager
from fractions import Fraction
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import signal
import stat
import statistics
import subprocess
import sys
import threading
import time

import forge
from forge import digest, publish, read_manifest, require
import products
import rounds
from products import category, compare
from rounds import JOBS, TARGETS, stamp

RESOURCE = Path('lib/clang/23')
TOOLS = ('clang-23', 'clang', 'clang++', 'clang-cl', 'clang-cpp', 'llc', 'lld')
PROCESS = frozenset(('ninja', 'ninja-build', 'cmake', 'clang', 'clang++', 'clang-23',
                     'clang3', 'clang3++', 'ld', 'ld64', 'ld.lld', 'ld64.lld', 'lld',
                     'cc1', 'cc1plus', 'gcc', 'g++', 'swift-frontend', 'swiftc',
                     'clang-tblgen', 'llvm-tblgen', 'llvm-min-tblgen', 'llc',
                     'cmake-gui', 'cpack', 'ctest', 'xcodebuild', 'make', 'gmake',
                     'clang-scan-deps', 'clang-cl', 'clang-cpp', 'clang-cc1',
                     'clang-linker-wr', 'clang-linker-wrapper', 'ld-classic'))
INTERVAL = 5
ERROR = (OSError, RuntimeError, ValueError, KeyError, subprocess.SubprocessError)
ABORT = ERROR + (KeyboardInterrupt,)


def script_hashes():
    return {p.name: digest(p) for p in (Path(__file__), Path(forge.__file__),
                                        Path(rounds.__file__), Path(products.__file__))}


def status(root, state, **details):
    event = dict(utc=stamp(), state=state, **details)
    publish(root / 'status.json', event)
    print(json.dumps(event), flush=True)


def count_builds(snapshot, owner):
    """Only process names and parent IDs are sampled. Persist counts only."""
    parents = {}
    active = set()
    for line in snapshot.splitlines():
        fields = line.split(None, 3)
        if len(fields) != 4:
            continue
        pid, parent, state, name = fields
        pid = int(pid)
        parents[pid] = int(parent)
        if not state.startswith(('T', 'Z')) and Path(name.strip('()')).name in PROCESS:
            active.add(pid)
    require(parents, 'empty process sample')
    local = 0
    for pid in active:
        seen = set()
        while pid in parents and pid != owner and pid not in seen:
            seen.add(pid)
            pid = parents[pid]
        if owner is not None and pid == owner:
            local += 1
    return dict(local=local, foreign=len(active) - local)


def sample(owner=None):
    snapshot = subprocess.check_output(
        ['/bin/ps', '-A', '-c', '-o', 'pid=,ppid=,state=,comm='],
        text=True, errors='replace', timeout=10)
    return dict(utc=stamp(), monotonic_ns=time.monotonic_ns(), load=os.getloadavg()[0],
                **count_builds(snapshot, owner))


@contextmanager
def quiet_worker(root, lock, seconds):
    """Require continuous quiet before acquiring the same lock other jobs use."""
    status(root, 'waiting', quiet_seconds=seconds)
    since = time.monotonic()
    while True:
        now = time.monotonic()
        if os.path.lexists(lock) or sample()['foreign']:
            since = now
        elif now - since >= seconds:
            break
        time.sleep(INTERVAL)
    with forge.reservation(lock):
        identity = lock.stat()
        require(not sample()['foreign'], 'another build started before lock acquisition')
        yield identity


def monitor(stop, pid, observations):
    while not stop.wait(INTERVAL):
        try:
            observations.append(sample(pid))
        except ERROR:
            observations.append(dict(utc=stamp(), unavailable=True))
            return


def measure(command, root, trial, env):
    observations = [sample()]
    require(not observations[0]['foreign'], 'another build active at launch')
    stop = threading.Event()
    with (trial / 'build.log').open('xb') as log:
        start = time.monotonic_ns()
        child = subprocess.Popen(command, cwd=root, env=env, stdout=log,
                                 stderr=subprocess.STDOUT, start_new_session=True)
        watcher = threading.Thread(target=monitor, args=(stop, child.pid, observations))
        watcher.start()
        try:
            # wait4 on Ninja excludes the concurrently sampled ps processes.
            _, code, usage = os.wait4(child.pid, 0)
            elapsed = time.monotonic_ns() - start
            child.returncode = os.waitstatus_to_exitcode(code)
        finally:
            stop.set()
            if child.returncode is None and child.poll() is None:
                os.killpg(child.pid, signal.SIGTERM)
                child.wait()
            watcher.join()
    observations.append(sample())
    publish(trial / 'activity.json', observations)
    gaps = [right['monotonic_ns'] - left['monotonic_ns']
            for left, right in zip(observations, observations[1:])
            if 'monotonic_ns' in left and 'monotonic_ns' in right]
    counts = sum(row.get('foreign', 0) for row in observations)
    missed = sum('unavailable' in row for row in observations)
    gap = max(gaps, default=elapsed)
    local = sum(row.get('local', 0) > 0 for row in observations)
    active_children = sum(row.get('local', 0) > 1 for row in observations)
    quiet = counts == 0 and missed == 0 and active_children > 0 and gap <= INTERVAL * 3 * 10**9
    return dict(ninja_ns=elapsed, child_user_s=usage.ru_utime, child_system_s=usage.ru_stime,
                exit=child.returncode, samples=len(observations), foreign_observations=counts,
                missed_samples=missed, longest_gap_ns=gap, local_samples=local,
                local_child_samples=active_children, quiet=quiet)


def driver_identity(path):
    path = path.resolve(strict=True)
    prefix = path.parent.parent
    require(os.access(path, os.X_OK) and path.is_file(), 'unusable compiler')
    resource = prefix / RESOURCE
    require((resource / 'include/stddef.h').is_file(), 'missing compiler resource headers')
    return dict(path=str(path), sha256=digest(path), resources=forge.inventory(resource))


def install_driver(root, driver):
    """Keep the resource path stable, and never mutate a mapped signed inode."""
    prefix = root / 'driver'
    path = Path(driver['path'])
    if not prefix.exists():
        binary = prefix / 'bin'
        binary.mkdir(parents=True)
        for name in ('clang', 'clang++'):
            (binary / name).symlink_to('clang-23')
        shutil.copytree(path.parent.parent / RESOURCE, prefix / RESOURCE, symlinks=True)
    target = prefix / 'bin/clang-23'
    staging = target.with_name('incoming')
    require(not os.path.lexists(staging), 'interrupted driver copy')
    shutil.copyfile(path, staging)
    staging.chmod(0o755)
    require(digest(staging) == driver['sha256'], 'changed driver')
    os.replace(staging, target)
    check_driver(prefix, driver)
    return prefix / 'bin'


def check_driver(prefix, expected):
    path = prefix / 'bin/clang-23'
    require(not path.is_symlink() and digest(path) == expected['sha256'], 'wrong staged binary')
    for name in ('clang', 'clang++'):
        require(os.readlink(path.with_name(name)) == 'clang-23', 'driver alias changed')
    require(forge.inventory(prefix / RESOURCE) == expected['resources'], 'resource tree changed')


def product_manifest(tree):
    """Account for every logged Ninja output, executable alias and resource."""
    lines = (tree / '.ninja_log').read_text().splitlines()
    require(lines and lines[0].startswith('# ninja log v'), 'invalid Ninja log')
    names = set()
    for line in lines[1:]:
        fields = line.split('\t')
        require(len(fields) == 5, 'malformed Ninja log entry')
        path = Path(fields[3])
        if path.is_absolute():
            path = path.relative_to(tree)
        require(path.parts and '..' not in path.parts, 'external Ninja product')
        names.add(path)
    require(names, 'empty Ninja graph')
    for subdir in (tree / 'bin', tree / RESOURCE):
        for child in subdir.rglob('*'):
            if child.is_symlink() or not child.is_dir():
                names.add(child.relative_to(tree))
    inventory = {}
    for path in sorted(names):
        item = tree / path
        resolved = item.resolve(strict=True)
        require(resolved.is_relative_to(tree) and resolved.is_file(),
                f'bad product: {path}')
        mode = item.lstat().st_mode
        if stat.S_ISLNK(mode):
            record = dict(kind='symlink', link=os.readlink(item))
        else:
            require(stat.S_ISREG(mode), 'non-file product')
            record = dict(kind='file', mode=stat.S_IMODE(mode), bytes=item.stat().st_size,
                          sha256=digest(item))
        inventory[str(path)] = record
    return inventory, len(names), len(lines) - 1


def verify_targets(tree, inventory):
    counts = Counter(map(category, inventory))
    # These are lower bounds for this exact 23.1.7 Release graph on macOS.
    # All entries and commands, including those above the floors, must match.
    for kind, minimum in [('object', 2800), ('library', 110), ('precompiled_header', 5)]:
        require(counts[kind] >= minimum, f'incomplete graph: {kind}')
    for name in TOOLS:
        path = tree / 'bin' / name
        require(str(Path('bin') / name) in inventory and path.stat().st_size
                and os.access(path, os.X_OK), f'missing executable: {name}')
    for alias in ('clang', 'clang++', 'clang-cl', 'clang-cpp'):
        require((tree / 'bin' / alias).samefile(tree / 'bin/clang-23'), 'broken output alias')
    require((tree / RESOURCE / 'include/stddef.h').is_file(), 'incomplete resources')
    return dict(counts)


def configuration(root, source, driver, profile, order, env, trial):
    tree = root / 'tree'
    require(not os.path.lexists(tree), 'work tree must be absent')
    version = subprocess.check_output([driver / 'clang', '--version'], env=env, text=True)
    require('23.1.7' in version and 'arm64-apple' in version, 'wrong compiler')
    for alias in ('clang', 'clang++'):
        path = subprocess.check_output([driver / alias, '-print-resource-dir'],
                                       cwd=root, env=env, text=True).strip()
        require(Path(path).samefile(driver.parent / RESOURCE), 'wrong driver resource lookup')
    arguments = forge.configure_command(source, tree, profile=profile, order=order)
    elapsed = forge.run_logged(arguments, root, env, trial / 'configure.log')
    data = forge.check_commands(tree, driver, False, profile, order)
    cache = (tree / 'CMakeCache.txt').read_text().splitlines()
    for line in cache:
        if '_COMPILER_LAUNCHER:' in line or '_LINKER_LAUNCHER:' in line:
            require(not line.partition('=')[2], 'unexpected launcher')
    command = ['ninja', '-C', str(tree), '-j', str(JOBS), *TARGETS]
    graph = subprocess.check_output(['ninja', '-C', tree, '-t', 'commands', *TARGETS],
                                    cwd=root, env=env)
    require(graph.count(b'\n') > 2800 and b'ccache ' not in graph and b'sccache ' not in graph,
            'incomplete or cached Ninja graph')
    require(os.fsencode(driver / 'clang++') in graph, 'missing C++ compiler in graph')
    (trial / 'commands.txt').write_bytes(graph)
    graph_sha = hashlib.sha256(graph).hexdigest()
    return command, dict(configure_ns=elapsed, commands_sha256=data['sha256'],
                         commands=data['entries'], graph_sha256=graph_sha)


def check_inputs(spec, source, profile):
    require(forge.validated_source(source) == spec['source'], 'source changed')
    require(script_hashes() == spec['scripts'], 'judge scripts changed')
    for tool in spec['tools'].values():
        require(digest(Path(tool['path'])) == tool['sha256'], 'host tool changed')
    require(digest(Path(spec['sdk']) / 'SDKSettings.json') == spec['sdk_sha256'], 'SDK changed')
    for driver in spec['drivers'].values():
        require(driver_identity(Path(driver['path'])) == driver, 'input driver changed')
    if profile:
        require(digest(profile) == spec['profile_sha256'], 'profile changed')
    if spec['order_sha256']:
        require(digest(forge.ORDER) == spec['order_sha256'], 'placement order changed')


def trial_dir(root, index):
    return root / f'trial-{index:03d}'


def trial_run(root, source, profile, spec, lock, lock_identity, rows):
    number = len(rows) + 1
    role = spec['schedule'][number - 1]
    trial = trial_dir(root, number)
    trial.mkdir()
    status(root, 'preparing', number=number, role=role)
    require(os.path.samestat(lock.stat(), lock_identity), 'shared lock replaced')
    temp = root / 'tmp'
    temp.mkdir()
    tree = root / 'tree'
    driver = spec['drivers']['B' if role == 'S' else role]
    if role == 'S':
        # Keep the first build's driver while releasing its scratch tree.
        retained = trial_dir(root, 1) / 'clang-23'
        driver = dict(driver, path=str(retained), sha256=rows[0]['products']['clang-23'])
    binary = install_driver(root, driver)
    env = forge.build_environment(binary, temp)
    allow = ('PATH', 'HOME', 'USER', 'LOGNAME', 'SHELL', 'CC', 'CXX', 'TMPDIR',
             'SOURCE_DATE_EPOCH', 'ZERO_AR_DATE', 'NINJA_STATUS', 'PYTHONDONTWRITEBYTECODE',
             'TZ', 'LC_ALL', 'DEVELOPER_DIR')
    env = {name: env[name] for name in allow if name in env}
    env['CLANG_MODULE_CACHE_PATH'] = str(temp / 'modules')
    status(root, 'configuring', number=number, role=role)
    command, config = configuration(root, source, binary, profile, spec['order_sha256'] is not None,
                                    env, trial)
    if rows:
        for key in ('commands_sha256', 'graph_sha256'):
            require(config[key] == rows[0][key], f'changed {key}')
    start = dict(number=number, role=role, driver_sha256=driver['sha256'], **config)
    publish(trial / 'start.json', start)
    status(root, 'building', number=number, role=role, driver_sha256=driver['sha256'])
    measured = measure(command, root, trial, env)
    publish(trial / 'stop.json', measured)
    require(measured['exit'] == 0, 'Ninja failed')
    status(root, 'verifying', number=number, role=role)
    check_driver(root / 'driver', driver)
    check_inputs(spec, source, profile)
    require(os.path.samestat(lock.stat(), lock_identity), 'shared lock replaced')
    require(digest(tree / 'compile_commands.json') == config['commands_sha256'],
            'compilation database changed during build')
    warnings = forge.profile_warnings(trial / 'build.log')
    require(not warnings['rejected'], 'invalid or stale profile')
    output, total, logged = product_manifest(tree)
    counts = verify_targets(tree, output)
    manifest = trial / 'manifest.json'
    publish(manifest, output)
    products = {name: digest(tree / 'bin' / name) for name in ('clang-23', 'llc', 'lld')}
    result = dict(**start, **measured, manifest_sha256=digest(manifest),
                  products=products, entries=total, logged=logged, by_type=counts,
                  untrained_tool_warnings=len(warnings['untrained_tools']), different=0)
    if rows:
        first = read_manifest(trial_dir(root, 1) / 'manifest.json')
        delta = compare(first, output, trial / 'differences.json')
        result['different'] = delta['different']
    if spec['action'] == 'self':
        require(forge.inventory(tree / RESOURCE) == driver['resources'],
                'self-built compiler resource mismatch')
        if number == 1:
            shutil.copy2(tree / 'bin/clang-23', trial / 'clang-23')
    publish(trial / 'result.json', result)
    keep = (spec['action'] == 'self' and number == 2) or result['different']
    # Only these two directories were created by this trial. No stale tree
    # can be adopted on resume, even after a crash during disposal.
    if not keep:
        shutil.rmtree(tree)
    shutil.rmtree(temp)
    return result


def schedule(action, blocks):
    if action == 'self':
        return 'BS'  # The supplied binary, then the compiler it built.
    return ''.join('ABBA' if index % 2 == 0 else 'BAAB' for index in range(blocks))


def totals(group):
    a = sum(row['ninja_ns'] for row in group if row['role'] == 'A')
    b = sum(row['ninja_ns'] for row in group if row['role'] == 'B')
    require(a > 0 and b > 0, 'missing timing')
    return dict(control_ns=a, candidate_ns=b, ratio=b / a, gain_pct=100 * (a - b) / a)


def score(rows):
    """Every clean block counts. Range of block gains bounds variation."""
    require(len(rows) % 4 == 0 and rows, 'incomplete balanced series')
    require(''.join(row['role'] for row in rows) == schedule('compare', len(rows) // 4),
            'wrong trial order')
    blocks = []
    valid = []
    gains = []
    starts = set()
    for index in range(0, len(rows), 4):
        group = rows[index:index + 4]
        require(all(row['ninja_ns'] > 0 for row in group), 'nonpositive measurement')
        order = ''.join(row['role'] for row in group)
        clean = all(row['quiet'] for row in group)
        pairs = [totals(group[:2]), totals(group[2:])]
        blocks.append(dict(order=order, clean=clean, adjacent=pairs, **totals(group)))
        if clean:
            valid.extend(group)
            starts.add(order[0])
            gains.append(Fraction(blocks[-1]['control_ns'] - blocks[-1]['candidate_ns'],
                                  blocks[-1]['control_ns']))
    result = dict(blocks=blocks, valid_blocks=len(gains), verdict='unsettled')
    if not valid:
        return result
    summary = totals(valid)
    spread = max(gains) - min(gains)
    result.update(summary, block_gain_range_pct=float(spread * 100),
                  median_block_gain_pct=float(statistics.median(gains) * 100))
    all_faster = all(pair['candidate_ns'] < pair['control_ns']
                     for block in blocks if block['clean'] for pair in block['adjacent'])
    advantage = Fraction(summary['control_ns'] - summary['candidate_ns'], summary['control_ns'])
    if len(starts) == 2:
        if all_faster and advantage > spread:
            result['verdict'] = 'win'
        elif advantage < 0:
            result['verdict'] = 'loss'
    return result


def summary(spec, rows):
    # No private paths, logs, environment data, server arguments or exception text.
    result = dict(action=spec['action'], source_kind=spec['source']['kind'],
                  source_sha256=spec['source']['llvm_sha256'], schedule=spec['schedule'],
                  driver_sha256={k: v['sha256'] for k, v in spec['drivers'].items()},
                  resources_sha256=spec['drivers']['B']['resources'],
                  target_profile_sha256=spec['profile_sha256'], target_order_sha256=spec['order_sha256'],
                  targets=list(TARGETS), jobs=JOBS, trials=rows, verdict='incomplete')
    if any(row['different'] for row in rows):
        result['verdict'] = 'product_mismatch'
    elif len(rows) == len(spec['schedule']):
        if spec['action'] == 'self':
            result['verdict'] = 'fixed_point'
        else:
            result.update(score(rows))
    return result


def load_rows(root, spec):
    rows = []
    for number, role in enumerate(spec['schedule'], 1):
        trial = trial_dir(root, number)
        if not trial.exists():
            break
        row = read_manifest(trial / 'result.json')
        require(row['number'] == number and row['role'] == role and row['exit'] == 0,
                'wrong trial identity or status')
        expected = (rows[0]['products']['clang-23'] if role == 'S'
                    else spec['drivers'][role]['sha256'])
        require(row['driver_sha256'] == expected, 'broken bootstrap chain')
        require(digest(trial / 'commands.txt') == row['graph_sha256'], 'recorded graph changed')
        require(digest(trial / 'manifest.json') == row['manifest_sha256'], 'manifest changed')
        if rows:
            for key in ('manifest_sha256', 'commands_sha256', 'graph_sha256'):
                require(row[key] == rows[0][key], f'prior {key} mismatch')
        for filename in ('start.json', 'stop.json'):
            for key, value in read_manifest(trial / filename).items():
                require(value == row[key], 'inconsistent trial record')
        require(not row['different'], 'cannot resume a mismatch')
        rows.append(row)
    require(len(rows) < len(spec['schedule']), 'series already complete')
    require(len(list(root.glob('trial-*'))) == len(rows), 'interrupted trial')
    require(not os.path.lexists(root / 'tree') and not os.path.lexists(root / 'tmp'),
            'interrupted workspace, retain for inspection')
    return rows


def prepare(args):
    source = args.source.resolve(strict=True)
    record = forge.validated_source(source)
    drivers = {'B': driver_identity(args.candidate)}
    profile = None
    if args.action == 'compare':
        require(record['kind'] == 'stock', 'timing target must be stock')
        drivers['A'] = driver_identity(args.control)
        require(drivers['A']['resources'] == drivers['B']['resources'], 'unequal resources')
        require(drivers['A']['sha256'] != drivers['B']['sha256'], 'identical drivers')
    elif args.profile:
        profile = forge.matched_profile(args.profile.resolve(strict=True), record)
    require(not args.order or digest(forge.ORDER) == forge.ORDER_DIGEST, 'changed layout')
    require(platform.system() == 'Darwin' and platform.machine() == 'arm64', 'use the ARM64 macOS worker')
    tools = {}
    for name in ('cmake', 'ninja', 'ld', 'ar', 'ranlib'):
        path = shutil.which(name)
        require(path, f'missing {name}')
        tools[name] = dict(path=path, sha256=digest(Path(path)))
    sdk = subprocess.check_output(['/usr/bin/xcrun', '--sdk', 'macosx', '--show-sdk-path'],
                                  text=True).strip()
    deployment = Path(sdk) / 'SDKSettings.json'
    # Keep ambient credentials and accidental CMake/Clang overrides out of the
    # experiment. The retained, non-secret control inputs stay in plan.json.
    root = args.out.resolve()
    lock = args.lock.absolute()
    require(not lock.is_relative_to(root), 'use the shared external lock')
    spec = dict(action=args.action, schedule=schedule(args.action, args.blocks), source=record,
                path=str(source), out=str(root), lock=str(lock), quiet_seconds=args.quiet_seconds,
                drivers=drivers, sdk=sdk, sdk_sha256=digest(deployment), tools=tools,
                system=platform.platform(), options=list(forge.OPTIONS), jobs=JOBS,
                targets=list(TARGETS), profile=str(profile) if profile else None,
                profile_sha256=digest(profile) if profile else None,
                order_sha256=forge.ORDER_DIGEST if args.order else None,
                scripts=script_hashes(),
                search_path=os.environ['PATH'], developer=os.environ.get('DEVELOPER_DIR'),
                home=os.environ.get('HOME'))
    if args.resume:
        require(read_manifest(root / 'plan.json') == spec, 'changed inputs on resume')
    else:
        inputs = [source, *(Path(d['path']).parent.parent for d in drivers.values())]
        if profile:
            inputs.append(profile.parent)
        forge.fresh(root, *inputs)
        publish(root / 'plan.json', spec)
    return root, lock, spec, source, profile


def run(args):
    os.umask(0o077)
    root, lock, spec, source, profile = prepare(args)
    try:
        with quiet_worker(root, lock, args.quiet_seconds) as identity:
            rows = load_rows(root, spec) if args.resume else []
            require(args.stop_after is None or len(rows) < args.stop_after <= len(spec['schedule']),
                    'stop position must follow the last complete trial')
            check_inputs(spec, source, profile)
            while len(rows) < len(spec['schedule']):
                require(shutil.disk_usage(root).free >= 5 * 2**30, 'low scratch volume space')
                rows.append(trial_run(root, source, profile, spec, lock, identity, rows))
                ledger = summary(spec, rows)
                publish(root / 'qualification.json', ledger)
                status(root, 'recorded', trial=rows[-1])
                require(not rows[-1]['different'], 'product mismatch')
                if len(rows) == args.stop_after and ledger['verdict'] == 'incomplete':
                    status(root, 'paused', completed=len(rows))
                    return 0
            status(root, 'complete', verdict=ledger['verdict'])
            return 0 if ledger['verdict'] in ('fixed_point', 'win') else 2
    except ABORT as error:
        status(root, 'failed', error=str(error))
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='action', required=True)
    bootstrap = sub.add_parser('self')
    bootstrap.add_argument('--profile', type=Path, help='forge training directory')
    bootstrap.add_argument('--order', action='store_true')
    timed = sub.add_parser('compare')
    timed.add_argument('--control', type=Path, required=True)
    timed.add_argument('--blocks', type=int, choices=range(1, 9), default=2)
    for command in (bootstrap, timed):
        command.add_argument('--source', type=Path, required=True)
        command.add_argument('--candidate', type=Path, required=True)
        command.add_argument('--out', type=Path, required=True)
        command.add_argument('--lock', type=Path, required=True)
        command.add_argument('--quiet-seconds', type=int, default=180)
        command.add_argument('--stop-after', type=int)
        command.add_argument('--resume', action='store_true')
    parser.set_defaults(order=False, profile=None, blocks=2)
    args = parser.parse_args()
    require(args.quiet_seconds >= 0, 'negative quiet interval')
    return run(args)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except ERROR as error:
        sys.exit(f'judge: {error}')
