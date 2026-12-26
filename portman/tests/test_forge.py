# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Exercise the construction invariants with small inputs and no compiler."""
from argparse import Namespace
import hashlib
import io
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import forge


class Construction(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()

    def test_source_tree_observes_names_links_modes_and_contents(self):
        sample = self.root / 'sample'
        sample.write_bytes(b'payload')
        observations = {forge.inventory(self.root)}
        sample.rename(self.root / 'other')
        observations.add(forge.inventory(self.root))
        sample.write_bytes(b'payload')
        observations.add(forge.inventory(self.root))
        sample.chmod(0o755)
        observations.add(forge.inventory(self.root))
        sample.write_bytes(b'other')
        observations.add(forge.inventory(self.root))
        sample.unlink()
        sample.symlink_to('other')
        observations.add(forge.inventory(self.root))
        sample.unlink()
        sample.symlink_to('does-not-exist')
        observations.add(forge.inventory(self.root))
        self.assertEqual(len(observations), 7)

    def test_reference_transaction(self):
        archive = self.root / 'llvm.tar.xz'
        with tarfile.open(archive, 'w:xz') as stream:
            for project in forge.PROJECTS:
                item = tarfile.TarInfo(f'{forge.LLVM_ROOT}/{project}/file')
                item.size = 2
                stream.addfile(item, io.BytesIO(b'OK'))
        dest = self.root / 'source'
        args = Namespace(archive=archive, out=dest, stxlib=None, kind='stock',
                         service=False, omit=[])
        with self.assertRaisesRegex(RuntimeError, 'wrong LLVM'):
            forge.prepare(args)
        self.assertFalse(dest.exists())
        with patch.object(forge, 'LLVM_DIGEST', forge.digest(archive)):
            forge.prepare(args)
            self.assertEqual(forge.validated_source(dest)['kind'], 'stock')
            with self.assertRaises(FileExistsError):
                forge.prepare(args)
            (dest / 'src/llvm/file').write_bytes(b'changed')
            with self.assertRaisesRegex(RuntimeError, 'changed after preparation'):
                forge.validated_source(dest)

    def test_stx_archive_names_and_modes(self):
        archive = self.root / 'input.tar'
        with tarfile.open(archive, 'w:') as stream:
            item = tarfile.TarInfo('test/tool')
            item.size = 3
            item.mode = 0o755
            stream.addfile(item, io.BytesIO(b'abc'))
        checksum = hashlib.sha256(b'test/tool\0\1' + hashlib.sha256(b'abc').digest())
        with patch.object(forge, 'STX_DIGEST', checksum.hexdigest()):
            forge.stx_snapshot(archive, self.root / 'out')
        self.assertEqual((self.root / 'out/test/tool').read_bytes(), b'abc')
        with self.assertRaisesRegex(RuntimeError, 'wrong STXlib'):
            forge.stx_snapshot(archive, self.root / 'mismatch')

    def test_archive_escape(self):
        for index, name in enumerate(('../escape', '/escape', 'good/../../escape')):
            archive = self.root / 'input.tar'
            with tarfile.open(archive, 'w:') as stream:
                item = tarfile.TarInfo(name)
                stream.addfile(item)
            with self.assertRaisesRegex(RuntimeError, 'unsafe STXlib'):
                forge.stx_snapshot(archive, self.root / str(index))
            self.assertFalse((self.root / 'escape').exists())

    def test_overlay_changes_only_an_existing_source(self):
        src = self.root / 'src'
        src.mkdir()
        target = src / 'unit'
        target.write_text('first\n')
        layer = self.root / 'unit.patch'
        layer.write_text('--- a/unit\n+++ b/unit\n@@ -1 +1 @@\n-first\n+second\n')
        result = forge.overlay(src, layer)
        self.assertEqual(result['after']['unit'], forge.digest(target))
        self.assertNotEqual(result['before'], result['after'])
        self.assertEqual(target.read_text(), 'second\n')
        with self.assertRaises(subprocess.CalledProcessError):
            forge.overlay(src, layer)
        self.assertEqual(target.read_text(), 'second\n')

    def test_reservation(self):
        lock = self.root / 'measure.lock'
        with self.assertRaisesRegex(RuntimeError, 'exception'):
            with forge.reservation(lock):
                with self.assertRaises(FileExistsError):
                    with forge.reservation(lock):
                        self.fail('second acquisition')
                raise RuntimeError('exception')
        self.assertFalse(lock.exists())
        with forge.reservation(lock):
            lock.rename(self.root / 'old')
            lock.write_text('replacement')
        self.assertEqual(lock.read_text(), 'replacement')

    def test_profiles_are_source_and_corpus_specific(self):
        profile = self.root / 'clang.profdata'
        profile.write_bytes(b'profile')
        source = dict(kind='stock')
        meta = dict(source=source, profile_sha256=forge.digest(profile),
                    corpus=forge.training_inputs())
        forge.publish(self.root / 'training.json', meta)
        self.assertEqual(forge.matched_profile(self.root, source), profile)
        with self.assertRaisesRegex(RuntimeError, 'different source'):
            forge.matched_profile(self.root, dict(kind='portman'))
        with patch.object(forge, 'TRAIN_FLAGS', ('-Odifferent',)):
            with self.assertRaisesRegex(RuntimeError, 'different profile training'):
                forge.matched_profile(self.root, source)
        profile.write_bytes(b'other')
        with self.assertRaisesRegex(RuntimeError, 'changed training profile'):
            forge.matched_profile(self.root, source)

    def test_flags_not_diagnostics(self):
        log = self.root / 'log'
        log.write_text('clang -Wprofile-instr-out-of-date ...\n'
                       'warning: unrelated\n'
                       'warning: hash mismatch in /a/llvm/tools/llc/main.cpp count discarded\n'
                       'warning: no profile data available for file "/a/clang/lib/Lex/Lexer.cpp"\n'
                       'warning: no profile data available for file "/a/lld/foo.cpp"\n'
                       'LLVM Profile Error: writing to file\n')
        issues = forge.profile_warnings(log)
        self.assertEqual(len(issues['untrained_tools']), 1)
        self.assertEqual(len(issues['rejected']), 3)

    def test_build_and_target_options_do_not_leak(self):
        source, tree = self.root / 'source', self.root / 'tree'
        source.mkdir()
        before = forge.configure_command(source, tree)
        self.assertEqual(before[7:], list(forge.OPTIONS))
        (source / 'stxlib').mkdir()
        command = forge.configure_command(source, tree, instrument=True)
        self.assertIn('-DLLVM_BUILD_INSTRUMENTED=IR', command)
        with self.assertRaises(RuntimeError):
            forge.configure_command(source, tree, instrument=True, profile='trained')
        self.assertEqual(before[7:], list(forge.OPTIONS))
        with patch.dict('os.environ', {'LLVM_PROFILE_FILE': 'wrong', 'CCACHE_DIR': 'wrong',
                                       'CFLAGS': '-O0', 'STX_SHAPING': 'on'}):
            environment = forge.build_environment(source / 'bin', tree)
        for word in ('CFLAGS', 'CCACHE_DIR', 'LLVM_PROFILE_FILE', 'STX_SHAPING'):
            self.assertNotIn(word, environment)
        self.assertEqual(environment['CXX'], str(source / 'bin/clang++'))


if __name__ == '__main__':
    unittest.main()
