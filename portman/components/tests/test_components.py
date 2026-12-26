# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Synthetic negative controls only. No external tool runs in these tests."""
from pathlib import Path
import shlex
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
import build
import component_probe as probe


class ComponentTests(unittest.TestCase):
    def setUp(self):
        storage = tempfile.TemporaryDirectory()
        self.addCleanup(storage.cleanup)
        self.path = Path(storage.name).resolve()
        self.tree = self.path / 'a b' / 'tree'
        self.bin = self.tree / 'bin'
        self.bin.mkdir(parents=True)
        self.driver = self.bin / 'clang++'
        self.driver.write_bytes(b'driver')
        self.lib = self.tree / 'lib'
        self.lib.mkdir()
        self.archives = []
        for name in ('clangBasic', 'clangFrontend', 'clangFrontendTool', 'clangDriver', 'LLVMSupport'):
            file = self.lib / f'lib{name}.a'
            file.write_bytes(name.encode())
            self.archives.append(file)
        self.command = shlex.join([str(self.driver), '-o', 'program', *map(str, self.archives)])

    def test_exact_closure(self):
        found = build.archives(self.command, self.tree, self.driver)
        self.assertEqual(found, sorted(self.archives))
        for extra in ('-lclangDriver', '@more', '-L/opt'):
            with self.subTest(extra=extra), self.assertRaises(RuntimeError):
                build.archives(self.command + ' ' + extra, self.tree, self.driver)

    def test_foreign_archive_and_wrong_compiler(self):
        outside = self.path / 'other.a'
        outside.write_bytes(b'mixed')
        with self.assertRaises(RuntimeError):
            build.archives(self.command + ' ' + shlex.quote(str(outside)), self.tree, self.driver)
        with self.assertRaises(RuntimeError):
            build.archives(self.command, self.tree, self.path / 'other')
        self.archives[0].unlink()
        self.archives[0].symlink_to(outside)
        with self.assertRaises(RuntimeError):
            build.archives(self.command, self.tree, self.driver)

    def test_pinned_archive(self):
        values = {'one.a': 'digest'}
        build.verify_archives(values, {'lib/one.a': {'sha256': 'digest'}})
        for records in ({}, {'lib/one.a': {'sha256': 'different'}}):
            with self.assertRaises(RuntimeError):
                build.verify_archives(values, records)

    def test_moved_build(self):
        (self.tree / 'CMakeCache.txt').write_text('CMAKE_CACHEFILE_DIR:INTERNAL=/absent\n')
        with self.assertRaisesRegex(RuntimeError, 'moved'):
            build.component_inputs(self.tree.parent, 'portman')
        with self.assertRaises(RuntimeError):
            build.cache_value(['key:INTERNAL=a', 'key:INTERNAL=b'], 'key')

    def test_exported_imports(self):
        imports = {'__ZN5clang3fooEv', '__ZN4llvm3barEv', '_memcpy'}
        original = {'__ZN5clang3fooEv', '__ZN4llvm3barEv', '_main'}
        self.assertEqual(2, build.resolved_imports(imports, original, original))
        with self.assertRaisesRegex(RuntimeError, 'missing'):
            build.resolved_imports(imports, original, {'__ZN5clang3fooEv'})
        with self.assertRaisesRegex(RuntimeError, 'no Clang'):
            build.resolved_imports({'_memcpy'}, original, original)

    def test_mach_exports(self):
        raw = 'Exports trie:\n0x01000000  __ZN5clang3fooEv [weak_def]\n[re-export] _ignored\n'
        with patch.object(build, 'command_output', return_value=raw):
            found = build.dynamic_exports(self.driver, self.bin, self.path, {})
        self.assertEqual(found, {'__ZN5clang3fooEv'})
        with patch.object(build, 'command_output', return_value='invalid'):
            with self.assertRaises(RuntimeError):
                build.dynamic_exports(self.driver, self.bin, self.path, {})

    def test_failed_reference(self):
        case = probe.Case('need object', probe.FRONT, ('-cc1',), artifact=probe.ELF)
        probe.validate(case, probe.Answer(0, b'', b'', probe.ELF + b'abc'))
        for answer in (probe.Answer(0, b'', b'', b''),
                       probe.Answer(0, b'', b'error', probe.ELF),
                       probe.Answer(1, b'', b'', probe.ELF)):
            with self.assertRaises(RuntimeError):
                probe.validate(case, answer)
        rejection = probe.Case('invalid option', probe.ASM, (), code=1, stderr=b'error:')
        with self.assertRaises(RuntimeError):
            probe.validate(rejection, probe.Answer(1, b'', b'', b''))

    def test_isolated_prefix(self):
        prefix = self.path / 'isolated'
        prefix.mkdir()
        images = {probe.FRONT: self.driver}
        probe.stage(prefix, images)
        staged = prefix / 'bin' / probe.FRONT
        self.assertFalse(staged.samefile(self.driver))
        self.assertFalse(staged.is_symlink())
        (prefix / 'bin/clang').symlink_to(self.driver)
        with self.assertRaises(RuntimeError):
            probe.stage(prefix, images)

    def test_route_inventory(self):
        cases = probe.cases(self.tree, self.path / 'bundle')
        self.assertEqual(len(cases), len({one.label for one in cases}))
        self.assertEqual({one.tool for one in cases}, {probe.FRONT, probe.ASM})
        self.assertTrue(any(case.code and case.tool == probe.ASM for case in cases))
        self.assertTrue(any(case.code and case.tool == probe.FRONT for case in cases))
        self.assertEqual(sum(case.args[0].startswith('@') for case in cases), 2)


if __name__ == '__main__':
    unittest.main()
