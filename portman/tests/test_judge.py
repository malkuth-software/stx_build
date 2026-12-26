# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Fixture tests for the judge. No compiler or LLVM job is launched."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import judge
from judge import forge


def timing(values):
    roles = judge.schedule('compare', 2)
    return [dict(role=role, ninja_ns=value, quiet=True) for role, value in zip(roles, values)]


class DecisionTests(unittest.TestCase):
    def test_all_blocks_win(self):
        rows = timing([100, 90, 91, 100, 90, 100, 100, 89])
        score = judge.score(rows)
        self.assertEqual(score['verdict'], 'win')
        self.assertAlmostEqual(score['ratio'], 0.9)
        self.assertAlmostEqual(score['block_gain_range_pct'], 1.0)
        self.assertEqual([b['order'] for b in score['blocks']], ['ABBA', 'BAAB'])
        self.assertEqual(score['blocks'][1]['adjacent'][1]['candidate_ns'], 89)

    def test_no_selective_wins(self):
        rows = timing([100, 80, 100, 100, 79, 100, 100, 81])
        self.assertEqual(judge.score(rows)['verdict'], 'unsettled')  # tie in one pair
        variable = timing([100, 99, 99, 100, 50, 100, 100, 50])
        self.assertEqual(judge.score(variable)['verdict'], 'unsettled')
        self.assertEqual(judge.score(rows[:4])['verdict'], 'unsettled')
        rows[0]['quiet'] = False
        score = judge.score(rows)
        self.assertEqual(score['verdict'], 'unsettled')
        self.assertEqual(score['valid_blocks'], 1)
        self.assertEqual(len(score['blocks']), 2)
        rows[-1]['quiet'] = False
        self.assertEqual(judge.score(rows)['valid_blocks'], 0)

    def test_loss_and_bad_orders(self):
        rows = timing([50, 60, 60, 50, 60, 50, 50, 60])
        self.assertEqual(judge.score(rows)['verdict'], 'loss')
        for bad in (rows[:3], rows[::-1], [], rows[:4] * 2):
            with self.assertRaises(RuntimeError):
                judge.score(bad)

    def test_process_ownership(self):
        ps = ('1 0 S launchd\n100 1 R ninja\n101 100 S sh\n102 101 U /bin/clang-23\n'
              '103 1 S clang++\n104 1 Z clang\n105 1 S other\n106 1 R ld64.lld\n')
        self.assertEqual(judge.count_builds(ps, 100), dict(local=2, foreign=2))
        self.assertEqual(judge.count_builds(ps, None), dict(local=0, foreign=4))
        with self.assertRaises(RuntimeError):
            judge.count_builds('', None)


def make_tree(tree, content):
    binary = tree / 'bin'
    binary.mkdir(parents=True)
    for name in ('clang-23', 'llc', 'lld'):
        (binary / name).write_bytes(content)
        (binary / name).chmod(0o755)
    for name in ('clang', 'clang++', 'clang-cpp', 'clang-cl'):
        (binary / name).symlink_to('clang-23')
    headers = tree / judge.RESOURCE / 'include'
    headers.mkdir(parents=True)
    (headers / 'stddef.h').write_text('a')
    return binary / 'clang-23'


def ninja_log(tree, *names):
    lines = ['# ninja log v7']
    for path in names:
        lines.append(f'1\t2\t300\t{path}\t123')
    (tree / '.ninja_log').write_text('\n'.join(lines) + '\n')


class FixtureTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.control = make_tree(self.root / 'control', b'control')
        self.candidate = make_tree(self.root / 'candidate', b'candidate')
        self.tree = self.root / 'test'
        self.tree.mkdir()

    def test_restage_and_verify(self):
        first = judge.driver_identity(self.control)
        second = judge.driver_identity(self.candidate)
        prefix = judge.install_driver(self.tree, first)
        inode = (prefix / 'clang').stat().st_ino
        again = judge.install_driver(self.tree, second)
        self.assertEqual(prefix, again)
        self.assertNotEqual((again / 'clang').stat().st_ino, inode)
        self.assertEqual((again / 'clang++').read_bytes(), b'candidate')
        (prefix.parent / judge.RESOURCE / 'include/stddef.h').write_text('b')
        with self.assertRaises(RuntimeError):
            judge.check_driver(prefix.parent, second)
        self.control.write_bytes(b'changed')
        with self.assertRaises(RuntimeError):
            judge.install_driver(self.tree, first)

    def test_missing_alias(self):
        driver = judge.driver_identity(self.control)
        binary = judge.install_driver(self.tree, driver)
        (binary / 'clang++').unlink()
        with self.assertRaises(FileNotFoundError):
            judge.check_driver(binary.parent, driver)

    def test_alias_mode_and_inventory(self):
        binary = make_tree(self.tree, b'one')
        ninja_log(self.tree, 'bin/clang-23', binary, 'bin/clang')
        inventory, entries, logged = judge.product_manifest(self.tree)
        self.assertEqual(entries, 8)
        self.assertEqual(logged, 3)
        self.assertEqual(inventory['bin/clang++'], dict(kind='symlink', link='clang-23'))
        self.assertEqual(inventory['bin/clang-23']['mode'], 0o755)
        with self.assertRaisesRegex(RuntimeError, 'incomplete graph'):
            judge.verify_targets(self.tree, inventory)
        binary.chmod(0o644)
        second = judge.product_manifest(self.tree)[0]
        delta = judge.compare(inventory, second, self.root / 'differences.json')
        self.assertEqual(delta['different'], 1)

    def test_reject_missing_and_external(self):
        make_tree(self.tree, b'one')
        (self.tree / 'link').symlink_to(self.control)
        for paths in ([], ['missing.o'], ['../control/bin/clang-23'], ['link'], [self.control]):
            ninja_log(self.tree, *paths)
            with self.assertRaises((RuntimeError, OSError, ValueError)):
                judge.product_manifest(self.tree)
        ninja_log(self.tree, 'bin/clang-23')
        (self.tree / 'bin/bad-alias').symlink_to('missing')
        with self.assertRaises(FileNotFoundError):
            judge.product_manifest(self.tree)

    def test_elapsed_status_and_monitor(self):
        observation = dict(monotonic_ns=1, foreign=0)
        with patch.object(judge, 'sample', return_value=observation):
            command = [sys.executable, '-B', '-c', 'raise SystemExit(7)']
            result = judge.measure(command, self.root, self.tree, os.environ)
        self.assertEqual(result['exit'], 7)
        self.assertGreater(result['ninja_ns'], 0)
        self.assertEqual(result['samples'], 2)
        self.assertFalse(result['quiet'])
        self.assertEqual(result['local_child_samples'], 0)
        with patch.object(judge, 'sample', return_value=dict(foreign=1)):
            with self.assertRaisesRegex(RuntimeError, 'active at launch'):
                judge.measure(command, self.root, self.tree, os.environ)

    def spec(self, action):
        drivers = {'B': judge.driver_identity(self.candidate)}
        if action == 'compare':
            drivers['A'] = judge.driver_identity(self.control)
        return dict(action=action, source=dict(kind='stock', llvm_sha256='fixture'),
                    drivers=drivers, order_sha256=None, profile_sha256=None,
                    schedule=judge.schedule(action, 2))

    def fake_config(self, root, source, driver, profile, order, env, trial):
        tree = root / 'tree'
        self.assertFalse(tree.exists())
        self.assertEqual(list((root / 'tmp').iterdir()), [])
        self.assertEqual(driver, root / 'driver/bin')
        tree.mkdir()
        (tree / 'compile_commands.json').write_text('[]')
        (trial / 'commands.txt').write_text('unchanged command graph')
        return [], dict(commands_sha256=judge.digest(tree / 'compile_commands.json'),
                        graph_sha256=judge.digest(trial / 'commands.txt'), configure_ns=42, commands=1)

    def fake_measure(self, command, root, trial, env):
        tree = root / 'tree'
        output = b'product'
        if getattr(self, 'different', False):
            output = trial.name.encode()
        make_tree(tree, output)
        ninja_log(tree, 'bin/clang-23', 'bin/llc', 'bin/lld')
        (trial / 'build.log').write_bytes(b'')
        elapsed = 100 if Path(env['CC']).read_bytes() == b'control' else 90
        return dict(exit=0, ninja_ns=elapsed, quiet=True)

    def invoke(self, action, *, resume=False, stop=None):
        spec = self.spec(action)
        lock = self.root / 'lock'
        setup = self.tree, lock, spec, self.root, None
        args = argparse.Namespace(quiet_seconds=0, resume=resume, stop_after=stop)
        oldmask = os.umask(0o077)
        try:
            with (patch.object(judge, 'prepare', return_value=setup),
                  patch.object(judge, 'check_inputs'),
                  patch.object(judge, 'verify_targets', return_value={}),
                  patch.object(judge, 'configuration', self.fake_config),
                  patch.object(judge, 'measure', self.fake_measure),
                  patch.object(judge, 'sample', return_value=dict(foreign=0)),
                  patch.object(judge.shutil, 'disk_usage', return_value=argparse.Namespace(free=10**11)),
                  patch('builtins.print')):
                return judge.run(args)
        finally:
            os.umask(oldmask)
            self.assertFalse(lock.exists())

    def test_self_chain_and_resume(self):
        self.assertEqual(self.invoke('self', stop=1), 0)
        self.assertFalse((self.tree / 'tree').exists())
        self.assertEqual(self.invoke('self', resume=True), 0)
        record = forge.read_manifest(self.tree / 'qualification.json')
        self.assertEqual(record['verdict'], 'fixed_point')
        first, second = record['trials']
        self.assertNotEqual(first['driver_sha256'], second['driver_sha256'])
        self.assertEqual(first['products']['clang-23'], second['driver_sha256'])
        self.assertEqual((self.tree / 'tree/bin/clang-23').read_bytes(), b'product')
        with self.assertRaisesRegex(RuntimeError, 'already complete'):
            judge.load_rows(self.tree, self.spec('self'))

    def test_compare_series(self):
        self.assertEqual(self.invoke('compare', stop=4), 0)
        self.assertEqual(self.invoke('compare', resume=True), 0)
        record = forge.read_manifest(self.tree / 'qualification.json')
        self.assertEqual(record['verdict'], 'win')
        self.assertNotIn(str(self.root), json.dumps(record))
        self.assertEqual(record['ratio'], 0.9)
        self.assertFalse((self.tree / 'tree').exists())

    def test_refuse_tampered_resume(self):
        self.invoke('compare', stop=2)
        (self.tree / 'trial-002/manifest.json').write_text('{}')
        with self.assertRaisesRegex(RuntimeError, 'manifest changed'):
            self.invoke('compare', resume=True)

    def test_missing_command_graph(self):
        self.invoke('compare', stop=2)
        (self.tree / 'trial-002/commands.txt').unlink()
        with self.assertRaises(FileNotFoundError):
            self.invoke('compare', resume=True)

    def test_interrupted_tree_never_reused(self):
        self.invoke('compare', stop=1)
        old_tree = self.tree / 'tree'
        old_tree.mkdir()
        marker = old_tree / 'preserve'
        marker.write_text('unrelated')
        with self.assertRaisesRegex(RuntimeError, 'interrupted workspace'):
            self.invoke('compare', resume=True)
        self.assertEqual(marker.read_text(), 'unrelated')

    def test_mismatch_preserved(self):
        self.different = True
        with self.assertRaisesRegex(RuntimeError, 'product mismatch'):
            self.invoke('compare')
        self.assertTrue((self.tree / 'tree').is_dir())
        record = forge.read_manifest(self.tree / 'qualification.json')
        self.assertEqual(record['verdict'], 'product_mismatch')
        self.assertEqual(record['trials'][1]['different'], 3)
        self.assertEqual(len(forge.read_manifest(self.tree / 'trial-002/differences.json')), 3)


if __name__ == '__main__':
    unittest.main()
