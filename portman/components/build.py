#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Build independent Clang 23.1.7 tools outside an existing Portman tree.

Run on the macOS arm64 worker. Inputs must be trusted. No generated package
file from a stranger is safe to include. Component tests load a native plugin
and run a small program built from the fixed source in component_probe.py.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import forge
from forge import digest, require
import component_probe

PORTS = ('clang3-cc1', 'clang3-cc1as')
RESOURCE = Path('lib/clang/23')


def cache_value(cache, name):
    values = [row.split('=', 1)[1] for row in cache if row.startswith(name + ':')]
    require(len(values) == 1, f'expected one {name} in the build cache')
    return values[0]


def component_inputs(root, kind):
    """Resolve a completed forge or fixed-point tree without reconfiguring it."""
    tree = root / 'tree'
    cache = (tree / 'CMakeCache.txt').read_text().splitlines()
    require(Path(cache_value(cache, 'CMAKE_CACHEFILE_DIR')).resolve() == tree,
            'moved CMake build')
    home = Path(cache_value(cache, 'CMAKE_HOME_DIRECTORY')).resolve(strict=True)
    require(home.name == 'llvm' and home.parent.name == 'src', 'unexpected LLVM root')
    source = home.parent
    driver = tree / 'bin/clang-23'
    require(driver.is_file() and not driver.is_symlink() and os.access(driver, os.X_OK),
            'expected a native compiler executable')
    require((tree / 'bin/clang++').samefile(driver), 'unexpected bootstrap compiler alias')
    manifest = None
    if (root / 'qualification.json').exists():
        record = forge.read_manifest(root / 'qualification.json')
        require(record['action'] == 'self' and record['verdict'] == 'fixed_point'
                and len(record['trials']) == 2, 'incomplete self-build')
        products = record['trials'][-1]['products']
        selection = forge.read_manifest(source.parent / 'source.json')
        require(record['source_kind'] == kind and record['source_sha256'] == selection['llvm_sha256'],
                'unexpected self-build source')
        require(record['resources_sha256'] == forge.inventory(tree / RESOURCE),
                'self-built compiler resources changed')
        inventory_file = root / 'trial-002/manifest.json'
        require(digest(inventory_file) == record['trials'][-1]['manifest_sha256'],
                'changed final self-build manifest')
        manifest = forge.read_manifest(inventory_file)
    elif (root / 'build.json').exists():
        record = forge.read_manifest(root / 'build.json')
        require(not record['options']['instrument'], 'instrumented compiler')
        products = record['products']
        selection = forge.read_manifest(source.parent / 'source.json')
        require(record['source'] == selection, 'different source selection')
    else:
        # The first native M4 bootstrap predates forge. It has a complete
        # versioned marker and the original release archive digest.
        record = forge.read_manifest(root / 'status.json')
        reference = forge.read_manifest(root / 'reference.json')
        require(kind == 'stock' and record['state'] == 'complete' and
                reference['source'] == forge.LLVM_DIGEST and source == root / 'src',
                'missing stock release proof')
        products = record['products']
        selection = None
    if selection is not None:
        require(selection['kind'] == kind and selection['archive'] == forge.LLVM_DIGEST,
                'wrong compiler release or kind')
        require(forge.validated_source(source.parent) == selection, 'stale source')
    for name in ('clang-23', 'llc'):
        require(digest(tree / 'bin' / name) == products[name], f'unverified tool {name}')
    return dict(tree=tree, source=source, driver=driver, sha=products['clang-23'],
                llc=products['llc'], manifest=manifest)


def archives(commands, tree, driver):
    """Require a closed static command, including transitive LLVM consumers."""
    used = set()
    for line in commands.splitlines():
        args = shlex.split(line)
        for arg in args:
            require(not arg.startswith(('@', '-lLLVM', '-lclang', '-L')),
                    f'implicit or indirect library lookup: {arg}')
            if not arg.endswith(('.a', '.dylib')):
                continue
            archive = Path(arg).resolve(strict=True)
            require(archive.parent == tree / 'lib' and archive.suffix == '.a',
                    f'foreign archive: {archive}')
            used.add(archive)
        if '-c' in args or '-o' in args:
            require(str(driver) in args, 'unexpected compiler executable')
    require({'libclangDriver.a', 'libclangBasic.a', 'libclangFrontend.a',
             'libclangFrontendTool.a', 'libLLVMSupport.a'} <= {p.name for p in used},
            'incomplete static target closure')
    return sorted(used)


def verify_archives(initial, manifest):
    if manifest is None:
        return
    for name, value in initial.items():
        record = manifest.get('lib/' + name)
        require(record and record.get('sha256') == value, f'unverified library {name}')


def command_output(command, cwd, env):
    return subprocess.check_output(command, cwd=cwd, env=env, text=True,
                                   errors='strict', timeout=120)


def compile_ports(out, env, candidate, control):
    tree = candidate['tree']
    source = candidate['source']
    driver = tree / 'bin/clang++'
    plugin = 'clang/examples/PrintFunctionNames/PrintFunctionNames.cpp'
    require(digest(source / plugin) == digest(control['source'] / plugin),
            'example plugin changed')
    build = out / 'build'
    configure = ['cmake', '-G', 'Ninja', '-S', str(HERE), '-B', str(build),
                 '-DCMAKE_BUILD_TYPE=Release', f'-DPORTMAN_TREE={tree}',
                 f'-DPORTMAN_SOURCE={source}', f'-DCMAKE_C_COMPILER={tree}/bin/clang',
                 f'-DCMAKE_CXX_COMPILER={driver}']
    forge.run_logged(configure, out, env, out / 'configure.log')
    commands = command_output(['ninja', '-C', build, '-t', 'commands', *PORTS], out, env)
    (out / 'commands.txt').write_text(commands)
    used = archives(commands, tree, driver)
    initial = {path.name: digest(path) for path in used}
    verify_archives(initial, candidate['manifest'])
    forge.run_logged(['ninja', '-C', build, '-j2', *PORTS], out, env, out / 'build.log')
    require(initial == {path.name: digest(path) for path in used}, 'changed library during link')
    forge.publish(out / 'archives.json', initial)
    (out / 'bin').mkdir()
    for name in PORTS:
        shutil.copy2(build / 'bin' / name, out / 'bin' / name)
    shutil.copytree(tree / RESOURCE, out / RESOURCE, symlinks=False)
    st = control['tree']
    src = control['source']
    # This is upstream's unmodified example. The host provides the plugin ABI.
    bundle = out / 'print-functions.bundle'
    flags = [st / 'bin/clang++', '-std=c++17', '-DNDEBUG', '-O2', '-fno-rtti',
             '-fno-exceptions', '-fPIC', '-bundle', '-Wl,-undefined,dynamic_lookup',
             '-I', src / 'clang/include', '-I', st / 'tools/clang/include',
             '-I', src / 'llvm/include', '-I', st / 'include',
             src / plugin, '-o', bundle]
    forge.run_logged(flags, out, env, out / 'plugin.log')
    return bundle


def resolved_imports(undefined, provider, replacement):
    needed = undefined.intersection(provider)
    require(any('5clang' in name for name in needed), 'no Clang imports from reference compiler')
    missing = needed.difference(replacement)
    require(not missing, f'missing {len(missing)} plugin exports: {sorted(missing)[:8]}')
    return len(needed)


def dynamic_exports(binary, tools, out, env):
    rows = command_output([tools / 'llvm-objdump', '--macho', '--exports-trie', binary],
                          out, env)
    names = set()
    for line in rows.splitlines():
        fields = line.split()
        if len(fields) >= 2 and fields[0].startswith('0x'):
            names.add(fields[1])
    require(names, 'no Mach-O symbols exported')
    return names


def inspect_images(tools, out, control, candidate, bundle, env):
    for name in PORTS:
        binary = out / 'bin' / name
        text = command_output(['/usr/bin/otool', '-L', binary], out, env)
        (out / (name + '.libraries')).write_text(text)
        linked = [l.strip().partition(' (')[0] for l in text.splitlines()[1:]]
        require(linked and all(l.startswith(('/usr/lib/', '/System/Library/')) for l in linked),
                'component depends on an external installation')
        symbols = command_output([tools / 'llvm-nm', '--format=just-symbols', '--defined-only',
                                  binary], out, env).splitlines()
        expected = '10cc1as_main' if name == 'clang3-cc1as' else '8cc1_main'
        other = '8cc1_main' if name == 'clang3-cc1as' else '10cc1as_main'
        require(any(s.startswith('__Z' + expected) for s in symbols), f'missing entry {name}')
        require(not any(s.startswith(('__Z' + other, '__Z10clang_main')) for s in symbols),
                f'unexpected integrated entry in {name}')
    undefined = command_output([tools / 'llvm-nm', '--format=just-symbols', '--undefined-only',
                                '--extern-only', bundle], out, env)
    imports = set(undefined.splitlines())
    exports = dynamic_exports(control['driver'], tools, out, env)
    count = resolved_imports(imports, exports, dynamic_exports(candidate['driver'], tools, out, env))
    port = out / 'bin' / PORTS[0]
    require(count == resolved_imports(imports, exports, dynamic_exports(port, tools, out, env)),
            'inconsistent plugin export count')
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('candidate', 'control', 'llvm-bin', 'out', 'lock'):
        parser.add_argument('--' + key, required=True, type=Path)
    args = parser.parse_args()
    require(platform.system() == 'Darwin' and platform.machine() == 'arm64',
            'the current qualification uses the M4 Mach-O toolchain')
    os.umask(0o077)
    with forge.reservation(args.lock):
        candidate = component_inputs(args.candidate.resolve(strict=True), 'portman')
        control = component_inputs(args.control.resolve(strict=True), 'stock')
        require(candidate['sha'] != control['sha'], 'identical drivers')
        inputs = [args.candidate, args.control, candidate['source'], control['source']]
        out = forge.fresh(args.out, *inputs)
        temp = out / 'tmp'
        temp.mkdir()
        env = dict(PATH=os.environ['PATH'], HOME=str(temp), TMPDIR=str(temp), LC_ALL='C',
                   TZ='UTC', ZERO_AR_DATE='1', SOURCE_DATE_EPOCH='1767225600',
                   CLANG_MODULE_CACHE_PATH=str(temp / 'modules'), PYTHONDONTWRITEBYTECODE='1')
        sdk = command_output(['/usr/bin/xcrun', '--sdk', 'macosx', '--show-sdk-path'], out, env)
        env['SDKROOT'] = sdk.strip()
        bundle = compile_ports(out, env, candidate, control)
        tools = args.llvm_bin.resolve(strict=True)
        imported = inspect_images(tools, out, control, candidate, bundle, env)
        products = {name: digest(out / 'bin' / name) for name in PORTS}
        require(len({*products.values(), candidate['sha'], control['sha']}) == 4,
                'duplicate component or driver binary')
        checks = component_probe.run(out, control, candidate, bundle, env)
        for item in (candidate, control):
            require(digest(item['driver']) == item['sha'], 'compiler changed during test')
            require(digest(item['tree'] / 'bin/llc') == item['llc'], 'llc changed during test')
        for name, sha in products.items():
            require(digest(out / 'bin' / name) == sha, 'component changed during test')
        report = dict(passed=True, compiler=candidate['sha'], reference=control['sha'],
                      products=products, plugin_sha256=digest(bundle), plugin_imports=imported,
                      resources=forge.inventory(out / RESOURCE), checks=checks)
        forge.publish(out / 'components.json', report)
        print(json.dumps(report, sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.SubprocessError) as error:
        sys.exit(f'components: {error}')
