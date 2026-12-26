# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Downstream conformance fixtures, without compiling or running any C/C++."""
from argparse import Namespace
from dataclasses import replace
from pathlib import Path
import io
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import dogfood as d


class Downstream(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.inputs = self.root / 'inputs'
        self.dest = self.root / 'dest'

    def fixture(self):
        repo = self.root / 'project'
        repo.mkdir()
        for name in ('a/z', 'a.c', 'a0', 'a/a', 'c/δ.c'):
            path = repo / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b'x')
        (repo / 'a0').chmod(0o755)
        git = ['git', '-C', str(repo), '-c', 'user.name=Test', '-c', 'user.email=test@example.invalid',
               '-c', 'commit.gpgsign=false', '-c', 'core.hooksPath=/dev/null']
        subprocess.run([*git, 'init', '-q'], check=True)
        subprocess.run([*git, 'add', '.'], check=True)
        subprocess.run([*git, 'commit', '-qm', 'fixture'], check=True)
        commit, tree = subprocess.check_output([*git, 'rev-parse', 'HEAD', 'HEAD^{tree}'],
                                               text=True).split()
        (repo / 'a0').write_bytes(b'not committed')
        (repo / 'untracked').write_text('unpublished')
        pin = d.Pin('project', commit, tree, 5, 5)
        with patch.dict(d.SUITES, {'one': (pin,)}):
            d.snapshot(Namespace(repos=self.root, out=self.inputs, suite='one'))
        return pin

    def test_exact_git_tree_and_modes(self):
        pin = self.fixture()
        d.unpack(self.inputs, pin, self.dest)
        self.assertEqual((self.dest / 'a0').read_bytes(), b'x')
        self.assertTrue(os.access(self.dest / 'a0', os.X_OK))
        self.assertFalse((self.dest / 'untracked').exists())
        self.assertTrue((self.dest / 'c/δ.c').is_file())

    def test_tree_is_checked_after_unpack(self):
        pin = replace(self.fixture(), count=6)
        with self.assertRaisesRegex(RuntimeError, 'source files disagree'):
            d.unpack(self.inputs, pin, self.dest)

    def test_corrupt_archive(self):
        pin = self.fixture()
        with (self.inputs / pin.filename()).open('ab') as f:
            f.write(b'x')
        with self.assertRaisesRegex(RuntimeError, 'archive or selection'):
            d.unpack(self.inputs, pin, self.dest)
        self.assertFalse(self.dest.exists())

    def test_unsafe_archive_is_refused_after_digest(self):
        pin = d.Pin('project', '1' * 40, '2' * 40, 1, 1)
        for i, (name, mode) in enumerate((('../outside', tarfile.REGTYPE),
                                         ('shadow', tarfile.SYMTYPE),
                                         ('.git/config', tarfile.REGTYPE))):
            root = self.root / f'input{i}'
            root.mkdir()
            path = root / pin.filename()
            with tarfile.open(path, 'w:gz', pax_headers={'comment': pin.commit}) as package:
                record = tarfile.TarInfo(name)
                record.type = mode
                record.size = 1
                record.linkname = '../outside'
                package.addfile(record, io.BytesIO(b'x'))
            d.publish(root / 'inputs.json', {pin.filename(): dict(
                sha256=d.digest(path), commit=pin.commit, tree=pin.tree)})
            with self.assertRaisesRegex(RuntimeError, 'invalid archived'):
                d.unpack(root, pin, root / 'extract')
            self.assertFalse((root / 'outside').exists())

    def test_mode_and_path_distinctions(self):
        oid = bytes(20)
        original = d.tree_hash([(Path('a'), b'100644', oid)])
        self.assertNotEqual(original, d.tree_hash([(Path('a'), b'100755', oid)]))
        self.assertNotEqual(original, d.tree_hash([(Path('b'), b'100644', oid)]))

    def test_ctest_requires_positive_status_and_complete_set(self):
        path = self.root / 'ctest.xml'
        base = ''.join(f'<testcase status="run" name="{name}"/>' for name in d.LIB_TESTS)
        path.write_text(f'<testsuite>{base}</testsuite>')
        self.assertEqual(d.ctest_report(path, 'stxlib'), sorted(d.LIB_TESTS))
        for altered in ('', base + base, base.replace('status="run"', 'status="notrun"', 1),
                        base.replace('/>', '><failure/></testcase>', 1),
                        base.replace('/>', '><skipped/></testcase>', 1)):
            path.write_text(f'<testsuite>{altered}</testsuite>')
            with self.assertRaises(RuntimeError):
                d.ctest_report(path, 'stxlib')

    def test_graph_tests_and_products_are_independent(self):
        same = dict(graphs={'g': '1'}, tests=['a', 'b'], products={'p': 1})
        self.assertEqual(d.compare([same, same]), {})
        other = dict(graphs={'g': '2'}, tests=['b'], products={'q': 1})
        changes = d.compare([same, other])
        self.assertEqual(changes, dict(graphs=['g'], tests=['a'], products=['p', 'q']))

    def test_product_completeness(self):
        tree = self.root / 'build'
        tree.mkdir()
        (tree / 'file.o').write_bytes(b'o')
        (tree / 'archive.a').write_bytes(b'a')
        (tree / 'libstxlib_state.dylib').write_bytes(b'l')
        for name in d.LIB_TESTS:
            (tree / name).write_bytes(b'\xcf\xfa\xed\xfe')
            (tree / name).chmod(0o755)
        (tree / '.ninja_log').write_text('# ninja log v7\n0\t2\t3\tfile.o\t0\n')
        actual, counts = d.outputs(self.root, 'stxlib')
        self.assertEqual(len(actual), len(d.LIB_TESTS) + 3)
        self.assertEqual(counts['program'], len(d.LIB_TESTS))
        (tree / 'file.o').unlink()
        with self.assertRaisesRegex(RuntimeError, 'missing linked'):
            d.outputs(self.root, 'stxlib')

    def test_weak_fixed_point_is_refused(self):
        d.publish(self.root / 'qualification.json', {
            'action': 'self', 'verdict': 'incomplete', 'trials': [{}, {}]})
        d.publish(self.root / 'plan.json', {})
        with self.assertRaisesRegex(RuntimeError, 'intact self-built'):
            d.qualified(self.root, 'portman')


if __name__ == '__main__':
    unittest.main()
