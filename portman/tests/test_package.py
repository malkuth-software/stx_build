# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Synthetic Mach-O headers exercise package construction without executing tools."""
from argparse import Namespace
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import forge
import package


def image(name, dependency=b'/usr/lib/libSystem.B.dylib'):
    tail = dependency + bytes(8 - len(dependency) % 8)
    length = 24 + len(tail)
    header = struct.pack('<8I', 0xfeedfacf, 0x100000C, 0, 2, 1, length, 0, 0)
    return header + struct.pack('<6I', 12, length, 24, 0, 0, 0) + tail + name.encode()


def store(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def program(path):
    store(path, image(path.name))
    path.chmod(0o700)
    return package.sha(path)


def save(path, record):
    store(path, json.dumps(record).encode())


class Distribution(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.checkout = self.root / 'checkout/portman'
        self.source = self.root / 'prepared/src'
        self.tree = self.root / 'built/tree'
        self.bin = self.tree / 'bin'
        self.args = Namespace(tree=self.tree, source=self.source, out=self.root / 'payload.tar.gz',
                              service=None, service_report=None, components=None, component_report=None)
        for project in package.LICENSES:
            store(self.source / project / 'LICENSE.TXT', project.encode())
        self.stx = self.source.parent / 'stxlib'
        store(self.stx / 'LICENSE', b'STX')
        store(self.stx / 'src/state/stx_minmallocpp/NOTICE', b'allocator')
        store(self.checkout.parent / 'LICENSE', b'Portman')
        store(self.checkout / 'distribution/USAGE.md', b'Use')
        store(self.checkout / 'package.py', b'Verify')
        self.enterContext(patch.object(package, 'HERE', self.checkout))
        self.resources = self.tree / package.RESOURCE
        store(self.resources / 'include/stddef.h', b'resource')
        store(self.resources / 'include/cuda_wrappers/new', b'cuda')
        self.products = {name: program(self.bin / name) for name in package.CORE}
        for name, target in package.ALIASES.items():
            if not name.startswith('clang3'):
                (self.bin / name).symlink_to(target)
        store(self.bin / 'secret.log', b'do not ship')
        self.inputs = dict(kind='portman', archive=forge.LLVM_DIGEST, projects=forge.PROJECTS,
                           patches=['selection'], llvm_sha256=forge.inventory(self.source),
                           stxlib=forge.STX_REVISION, stxlib_sha256=forge.inventory(self.stx))
        save(self.source.parent / 'source.json', self.inputs)
        self.plan = dict(source=self.inputs, action='self', profile_sha256=None,
                         order_sha256=None, path=str(self.root), private='do not ship',
                         drivers={'B': {'sha256': self.products['clang-23']}})
        sample = dict(products=self.products, manifest_sha256='0'*64, exit=0,
                      different=0, driver_sha256=self.products['clang-23'])
        self.proof = dict(action='self', verdict='fixed_point', source_kind='portman',
                          source_sha256=self.inputs['llvm_sha256'], trials=[sample, sample],
                          resources_sha256=forge.inventory(self.resources), target_profile_sha256=None,
                          target_order_sha256=None)
        self.save_proof()

    def save_proof(self):
        save(self.tree.parent / 'plan.json', self.plan)
        save(self.tree.parent / 'qualification.json', self.proof)

    def reject(self):
        with self.assertRaises(ValueError):
            package.pack(self.args)
        self.assertFalse(os.path.lexists(self.args.out))

    def test_repeated_pack_relocated_links_and_exact_tools(self):
        result = package.pack(self.args)
        first = self.args.out
        second = self.root / 'again.tar.gz'
        self.args.out = second
        for filename in self.bin.iterdir():
            if not filename.is_symlink():
                os.utime(filename, (1777777777, 1777777777))
        self.assertEqual(result, package.pack(self.args))
        self.assertEqual(first.read_bytes(), second.read_bytes())
        unpack = self.root / 'moved prefix'
        self.assertEqual(result, package.read_archive(second, result['archive_sha256'], unpack))
        for name, target in package.ALIASES.items():
            self.assertEqual(os.readlink(unpack / 'bin' / name), target)
            self.assertEqual(package.sha(unpack / 'bin' / name), self.products[target])
        self.assertEqual(forge.inventory(unpack / package.RESOURCE), self.proof['resources_sha256'])
        self.assertFalse((unpack / 'bin/secret.log').exists())
        with tarfile.open(first) as stream:
            self.assertEqual(stream.extractfile(package.PREFIX+'/bin/clang-23').read(), image('clang-23'))
            for member in stream:
                self.assertEqual((member.uid, member.gid, member.mtime), (0, 0, 0))
        expanded = gzip.decompress(first.read_bytes())
        self.assertNotIn(b'do not ship', expanded)
        self.assertNotIn(os.fsencode(self.root), expanded)

    def test_detached_verifier_needs_no_checkout(self):
        expected = package.pack(self.args)
        verifier = self.root / 'verify.py'
        store(verifier, Path(package.__file__).read_bytes())
        command = [sys.executable, '-I', '-B', verifier, 'verify', '--archive', self.args.out,
                   '--sha256', expected['archive_sha256']]
        run = subprocess.run(command, cwd=self.root, check=True, capture_output=True)
        self.assertEqual(json.loads(run.stdout), expected)
        bad = subprocess.run(command[:-1] + ['0'*64], cwd=self.root, capture_output=True)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn(b'digest mismatch', bad.stderr)

    def test_non_overwriting_archive_and_prefix(self):
        package.pack(self.args)
        with self.assertRaises(ValueError):
            package.pack(self.args)
        prefix = self.root / 'occupied'
        prefix.mkdir()
        with self.assertRaises(FileExistsError):
            package.read_archive(self.args.out, destination=prefix)
        self.assertFalse(list(prefix.iterdir()))

    def test_invalid_qualification(self):
        self.proof['verdict'] = 'incomplete'
        self.save_proof()
        self.reject()
        self.proof['verdict'] = 'fixed_point'
        self.proof['trials'][0]['different'] = 1
        self.save_proof()
        self.reject()

    def test_mismatched_driver_and_source(self):
        path = self.bin / 'clang-23'
        path.write_bytes(image('wrong'))
        self.reject()
        path.write_bytes(image('clang-23'))
        store(self.source / 'llvm/LICENSE.TXT', b'changed source')
        with self.assertRaises(RuntimeError):
            package.pack(self.args)
        self.assertFalse(self.args.out.exists())

    def test_escaped_alias_and_missing_resource(self):
        alias = self.bin / 'clang'
        alias.unlink()
        alias.symlink_to('../secret.log')
        self.reject()
        alias.unlink()
        alias.symlink_to('clang-23')
        (self.resources / 'include/cuda_wrappers/new').unlink()
        self.reject()

    def test_macho_and_local_paths(self):
        data = image('/Users/private')
        item = package.contents(io.BytesIO(data), len(data), True)
        self.assertTrue(item['local_labels'])
        self.assertEqual(item['sha256'], hashlib.sha256(data).hexdigest())
        self.assertNotIn('private', str(item))
        for library in (b'@rpath/libx.dylib', b'/usr/lib/../local/tool', b'/Volumes/private.dylib'):
            data = image('tool', library)
            with self.assertRaises(ValueError):
                package.contents(io.BytesIO(data), len(data), True)
        data = image('tool')
        for offset in (0, 4, 12, 16, 20, 36, 40):
            bad = bytearray(data)
            bad[offset:offset + 4] = bytes(4)
            with self.assertRaises(ValueError):
                package.contents(io.BytesIO(bad), len(bad), True)

    def test_integrity_and_truncation(self):
        package.pack(self.args)
        archive = self.args.out
        with self.assertRaises(ValueError):
            package.read_archive(archive, '0'*64)
        payload = gzip.decompress(archive.read_bytes())
        for broken in (payload.replace(b'resource\0', b'wrotody!\0'), payload[:-1],
                       payload + b'x', payload.replace(b'bin/clang3\0', b'bin/llama3\0')):
            self.assertNotEqual(payload, broken)
            archive.write_bytes(gzip.compress(broken))
            with self.assertRaises((ValueError, EOFError)):
                package.read_archive(archive)

    def test_path_and_link_injection(self):
        inputs, manifest = package.from_tree(self.args)
        for name in ('../x', '/etc/something', 'bin/external', 'lib/clang/23/include/../x',
                     'lib/clang/23/include/double//x', 'lib/clang/23/include/escape\\x'):
            files = dict(manifest['files'])
            files[name] = files['bin/llc']
            with self.assertRaises(ValueError):
                package.validate(dict(manifest, files=files))
        with self.assertRaises(ValueError):
            package.validate(dict(manifest, aliases={'clang': '../escape'}))
        store(inputs['bin/clang-23'], b'different')
        with self.assertRaises((ValueError, EOFError)):
            package.write_archive(self.args.out, inputs, manifest)

    def test_optional_components(self):
        self.args.components = self.root / 'components'
        self.args.component_report = self.root / 'components.json'
        extra = {'clang3-cc1': program(self.args.components / 'clang3-cc1')}
        report = dict(passed=True, compiler=self.products['clang-23'], products=extra)
        save(self.args.component_report, report)
        self.args.service = self.root / 'clang3-service'
        self.args.service_report = self.root / 'service.json'
        for name in ('__init__.py', '__main__.py'):
            store(self.checkout / 'client' / name, b'client')
        proof = dict(passed=True, images=dict(compiler=self.products['clang-23'],
                     service=program(self.args.service)), client=package.sha(self.checkout / 'client/__init__.py'))
        save(self.args.service_report, proof)
        self.assertTrue(package.pack(self.args)['service'])
        self.args.out = self.root / 'rejected.tar.gz'
        proof['images']['compiler'] = '0'*64
        save(self.args.service_report, proof)
        self.reject()
        save(self.args.component_report, dict(report, products={'other': '0'*64}))
        self.args.service = self.args.service_report = None
        self.reject()

    def test_seeded_requires_fixed_header_inventory_and_no_instrumentation(self):
        details = dict(source=self.inputs, products=self.products, options=dict(
            instrument=True, order_sha256=None, profile_sha256=None))
        save(self.tree.parent / 'plan.json', details)
        save(self.tree.parent / 'build.json', details)
        self.reject()
        details['options']['instrument'] = False
        save(self.tree.parent / 'plan.json', details)
        save(self.tree.parent / 'build.json', details)
        self.reject()
        with patch.object(package, 'M4_SEED_RESOURCES', self.proof['resources_sha256']):
            self.assertEqual(package.pack(self.args)['origin']['build'], 'seeded')


if __name__ == '__main__':
    unittest.main()
