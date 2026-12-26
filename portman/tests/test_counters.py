# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Synthetic graph, sidecar and checkpoint tests. No compiler is run."""
import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import counters
from counters import forge, judge

O = 'lib/IR/CMakeFiles/LLVMCore.dir/foo.cpp.o'
P = 'tools/clang/lib/AST/CMakeFiles/obj.clangAST.dir/cmake_pch.hxx.pch'
EXPECTED = {'.o': 1, '.pch': 1}
ROW = b'17 1234 6789 30 15 0 0 900\n'


def ninja_log(tree, entries):
    log = ['# ninja log v7']
    for name, begin in entries:
        log.append(f'{begin}\t6\t9900\t{name}\t7a')
    (tree / '.ninja_log').write_text('\n'.join(log) + '\n')


def create_products(tree):
    for key in (O, P):
        item = tree / key
        item.parent.mkdir(exist_ok=True, parents=True)
        item.write_bytes(b'direct result')
    ninja_log(tree, [(P, 0), (O, 2), (tree / O, 2)])


def installation(root, data):
    binary = root / 'bin'
    binary.mkdir(parents=True)
    for name in ('clang-23', 'llc', 'lld'):
        path = binary / name
        path.write_bytes(data)
        path.chmod(0o755)
    for name in ('clang', 'clang++', 'clang-cl', 'clang-cpp'):
        (binary / name).symlink_to('clang-23')
    headers = root / judge.RESOURCE / 'include'
    headers.mkdir(parents=True)
    (headers / 'stddef.h').write_text('resource')
    return binary / 'clang-23'


class Fixture(unittest.TestCase):
    def setUp(self):
        private = tempfile.TemporaryDirectory()
        self.addCleanup(private.cleanup)
        self.root = Path(private.name).resolve()
        self.tree = self.root / 'tree'
        self.driver = self.root / 'driver/bin'
        self.launcher = self.root / 'count_driver'
        self.obj = self.tree / (O + '.counter')
        self.pch = self.tree / (P + '.counter')
        self.jobs = {O, P}
        self.plain = (f'{self.driver}/clang++ -MD -o {O} -c foo.cpp\n'
                      f'{self.driver}/clang++ -x c++-header -o {P} -c cmake_pch.hxx\n'
                      f': && {self.driver}/clang++ -o clang {O} && :\n')
        self.measured = self.plain.replace(str(self.driver), f'{self.launcher} {self.driver}', 2)
        limits = patch.object(counters, 'EXPECTED', EXPECTED)
        limits.start()
        self.addCleanup(limits.stop)

    def compare(self, text):
        return counters.compare_graph(self.plain.encode(), text.encode(), self.tree,
                                      self.launcher, self.driver)

    def prepare(self):
        create_products(self.tree)
        self.obj.write_bytes(ROW)
        self.pch.write_bytes(ROW.replace(b'17 ', b'18 '))
        self.manifest = judge.product_manifest(self.tree)[0]

    def collect(self):
        return counters.reconcile(self.tree, self.jobs, self.manifest, 0)

    def test_exact_launcher_change(self):
        self.assertEqual(set(self.compare(self.measured)), self.jobs)
        for text in (self.measured.replace('-MD', '-O2'), self.measured.replace('clang++', 'clang'),
                     self.measured.replace('clang++', 'wrong-alias'),
                     self.measured.replace(str(self.launcher) + ' ', '', 1),
                     self.measured.replace(str(self.launcher), 'other'),
                     self.measured.replace(': && ', ': && unexpected '), self.measured + 'extra\n'):
            with self.subTest(text=text), self.assertRaises(RuntimeError):
                self.compare(text)

    def test_measured_configuration(self):
        reference = judge.trial_dir(self.root, 0)
        trial = judge.trial_dir(self.root, 1)
        reference.mkdir()
        trial.mkdir()
        (reference / 'commands.txt').write_text(self.plain)
        forge.publish(reference / 'manifest.json', {O: {}, P: {}})
        library = self.driver.parent / judge.RESOURCE
        library.mkdir(parents=True)
        entries = [dict(output=str(self.tree / k), directory=str(self.tree), file='source.cpp')
                   for k in self.jobs]
        forge.publish(reference / 'compile_commands.json', entries)
        checksum = forge.digest(reference / 'compile_commands.json')

        def prepare(argv, root, env, log):
            for lang in ('C', 'CXX'):
                self.assertIn(f'-DCMAKE_{lang}_COMPILER_LAUNCHER={self.launcher}', argv)
            self.tree.mkdir()
            forge.publish(self.tree / 'compile_commands.json', entries)
            return 55

        responses = ['clang version 23.1.7 arm64-apple', str(library), str(library),
                     self.measured.encode()]
        with (patch.object(forge, 'run_logged', prepare),
              patch.object(forge, 'check_commands', return_value=dict(sha256=checksum, entries=2)),
              patch('subprocess.check_output', side_effect=responses)):
            command, _, jobs = counters.configure(self.root, self.root / 'source', self.driver, {},
                                                  trial, self.launcher, [dict(commands_sha256=checksum)])
        self.assertEqual(command, ['ninja', '-C', str(self.tree), '-j', '4', *judge.TARGETS])
        self.assertEqual(set(jobs), self.jobs)
        self.assertEqual(forge.digest(trial / 'compile_commands.json'), checksum)

    def test_duplicate_action(self):
        self.plain = self.plain.replace(P, O)
        with self.assertRaisesRegex(RuntimeError, 'duplicate'):
            self.compare(self.measured.replace(P, O))

    def test_database(self):
        item = dict(output=O, file='/source/foo.cpp', directory=str(self.tree))
        pch = dict(output=str(self.tree / P), file='local.hxx', directory=str(self.tree))
        sources = counters.database_files([item, pch, dict(output='other.o')], self.tree, self.jobs)
        self.assertEqual(sources, {O: '/source/foo.cpp', P: str(self.tree / 'local.hxx')})
        for database in ([item], [item, pch, item], [item, dict(pch, directory='other')],
                         [item, dict(pch, output='../escape')]):
            with self.assertRaises((RuntimeError, ValueError)):
                counters.database_files(database, self.tree, self.jobs)

    def test_launcher_in_database(self):
        item = dict(output=O, command='clang++ -O3 -o a.o -c a.cpp')
        launched = dict(item, command=str(self.launcher) + ' ' + item['command'])
        counters.compare_database([item], [item], self.launcher)
        counters.compare_database([item], [launched], self.launcher)
        for changed in ([], [dict(launched, output=P)], [dict(item, command='clang++ -O2')],
                        [dict(item, command='unrelated ' + item['command'])]):
            with self.assertRaises(RuntimeError):
                counters.compare_database([item], changed, self.launcher)

    def test_absolute_and_relative_alias(self):
        self.prepare()
        result = counters.totals(self.collect())
        self.assertEqual(result['all']['jobs'], 2)
        self.assertEqual(result['objects']['instructions'], 1234)
        self.assertEqual(result['pch']['cycles'], 6789)
        for extra in ((O, 2), (self.tree / O, 1), ('./' + O, 2)):
            ninja_log(self.tree, [(O, 2), (P, 0), extra])
            with self.assertRaises(RuntimeError):
                self.collect()

    def test_refuse_unlogged_or_missing_product(self):
        self.prepare()
        ninja_log(self.tree, [(P, 0)])
        with self.assertRaisesRegex(RuntimeError, 'records'):
            self.collect()
        ninja_log(self.tree, [(P, 0), (O, 2)])
        del self.manifest[O]
        with self.assertRaisesRegex(RuntimeError, 'inventory'):
            self.collect()

    def test_sidecar_coverage_and_identity(self):
        self.prepare()
        orphan = self.tree / 'orphan.counter'
        orphan.write_bytes(ROW)
        with self.assertRaisesRegex(RuntimeError, 'unclaimed'):
            self.collect()
        orphan.unlink()
        self.obj.unlink()
        with self.assertRaisesRegex(RuntimeError, 'missing'):
            self.collect()
        self.obj.symlink_to(self.pch)
        with self.assertRaisesRegex(RuntimeError, 'invalid'):
            self.collect()
        self.obj.unlink()
        self.obj.write_bytes(self.pch.read_bytes())
        with self.assertRaisesRegex(RuntimeError, 'duplicated'):
            self.collect()
        self.obj.write_bytes(ROW)
        os.utime(self.obj, (1, 1))
        with self.assertRaisesRegex(RuntimeError, 'stale'):
            self.collect()

    def test_precise_fields_and_bounds(self):
        self.prepare()
        for data in (b'', ROW[:-1], ROW * 2, b'1 2 3 4 5 6 7\n', b'0 1 2 3 4 5 6 7\n',
                     b'1 0 2 3 4 5 6 7\n', b'1 2 0 3 4 5 6 7\n', b'1 2 3 -1 5 6 7 8\n',
                     b'1 2 3 18446744073709551616 4 5 6 7\n', b'1 2 3 4 5 6 7 8 extra\n'):
            self.obj.write_bytes(data)
            with self.assertRaises(RuntimeError):
                self.collect()

    def test_ranking_is_weighted_and_private(self):
        self.prepare()
        self.sets = []
        for i, work in enumerate(((1000, 10), (900, 15), (870, 15), (970, 10))):
            jobs = self.collect()
            jobs[O]['instructions'], jobs[P]['instructions'] = work
            self.sets.append(jobs)
        root = self.root / 'original'
        sources = {O: str(root / 'llvm/lib/IR/foo.cpp'), P: str(self.tree / 'local.hxx')}
        ranked, groups = counters.ranking(self.sets, sources, root)
        self.assertEqual([row['group'] for row in ranked], ['LLVMCore', 'obj.clangAST'])
        self.assertEqual([row['instructions']['delta'] for row in groups], [-200, 10])
        self.assertAlmostEqual(sum(row['stock_share_pct'] for row in groups), 100)
        self.assertEqual(ranked[0]['source'], 'llvm/lib/IR/foo.cpp')
        self.assertEqual(ranked[1]['source'], 'generated')
        self.assertEqual(len(counters.leaders(ranked, -1)), 1)
        self.assertEqual(len(counters.leaders(ranked, 1)), 1)
        self.assertNotIn('output', counters.leaders(ranked, 1)[0])
        self.assertNotIn(str(self.root), json.dumps(ranked))
        del self.sets[2][P]
        with self.assertRaisesRegex(RuntimeError, 'inconsistent ranking'):
            counters.ranking(self.sets, sources, root)


class Campaign(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        self.out = self.root / 'campaign'
        self.tree = self.out / 'tree'
        self.lock = self.root / 'lock'
        self.control = installation(self.root / 'control', b'first')
        self.candidate = installation(self.root / 'candidate', b'second')
        self.spec = dict(schedule='ABBA', path=str(self.root), sdk='/SDK', source=dict(llvm_sha256='a'),
                         drivers=dict(A=judge.driver_identity(self.control), B=judge.driver_identity(self.candidate)))
        self.roles = []

    def config(self, root, source, driver, profile, order, env, trial):
        self.tree.mkdir()
        database = self.tree / 'compile_commands.json'
        database.write_text('[]')
        command = trial / 'commands.txt'
        command.write_bytes(b'graph')
        return [], dict(commands_sha256=forge.digest(database), graph_sha256=forge.digest(command),
                        configure_ns=42, commands=2)

    def configure(self, root, source, driver, env, trial, launcher, previous):
        cmd, meta = self.config(root, source, driver, None, False, env, trial)
        database = self.tree / 'compile_commands.json'
        entries = [dict(output=k, directory=str(self.tree), file='fixture.cpp') for k in (O, P)]
        database.write_text(json.dumps(entries))
        (trial / 'compile_commands.json').write_bytes(database.read_bytes())
        meta['commands_sha256'] = forge.digest(database)
        sources = {k: 'fixture.cpp' for k in (O, P)}
        return cmd, meta, sources

    def sample(self, command, root, trial, env):
        role = Path(env['CC']).read_bytes()
        self.roles.append(role)
        installation(self.tree, b'modified' if getattr(self, 'modified', False) and
                     len(self.roles) == 2 else b'tool')
        create_products(self.tree)
        if len(self.roles) > 1:
            for index, key in enumerate((O, P)):
                line = ROW.replace(b'17 ', f'{index + 13} '.encode())
                if getattr(self, 'nested', False):
                    line = line.replace(b' 0 0 ', b' 5 1 ')
                (self.tree / (key + '.counter')).write_bytes(line)
        (trial / 'build.log').write_bytes(b'')
        (trial / 'activity.json').write_bytes(b'[]')
        return dict(exit=0, quiet=True, samples=1, foreign_observations=0)

    def compile_launcher(self, cmd, cwd, env, log):
        self.assertEqual(cmd[-3], counters.NATIVE)
        self.assertIn('-isysroot', cmd)
        output = cmd[-1]
        output.write_bytes(b'fake launcher')
        output.chmod(0o755)
        return 3

    def invoke(self, stop=4, resume=False):
        if not resume:
            self.out.mkdir()
        setup = self.out, self.lock, self.spec, self.root, None
        args = argparse.Namespace(resume=resume, quiet_seconds=0, stop_after=stop)
        old = os.umask(0o077)
        try:
            with ExitStack() as stack:
                stack.enter_context(patch.object(judge, 'prepare', return_value=setup))
                stack.enter_context(patch.object(judge, 'sample', return_value=dict(foreign=0)))
                stack.enter_context(patch.object(judge, 'measure', self.sample))
                stack.enter_context(patch.object(judge, 'verify_targets', return_value=dict(object=1)))
                stack.enter_context(patch.object(judge, 'check_inputs'))
                stack.enter_context(patch.object(forge, 'run_logged', self.compile_launcher))
                stack.enter_context(patch.object(counters, 'configure', self.configure))
                stack.enter_context(patch.object(counters, 'EXPECTED', EXPECTED))
                stack.enter_context(patch.object(counters.shutil, 'disk_usage',
                                                 return_value=argparse.Namespace(free=10**11)))
                stack.enter_context(patch('builtins.print'))
                counters.run(args)
        finally:
            os.umask(old)
            self.assertFalse(self.lock.exists())

    def test_pause_resume(self):
        self.invoke(stop=0)
        self.assertFalse(self.tree.exists())
        self.invoke(stop=2, resume=True)
        self.invoke(resume=True)
        self.assertEqual(self.roles, [b'first', b'first', b'second', b'second', b'first'])
        report = forge.read_manifest(self.out / 'counters.json')
        self.assertEqual(report['coverage'], 'complete')
        self.assertEqual(report['measured_change']['all']['instructions']['delta'], 0)
        self.assertEqual(len(report['trials']), 4)
        self.assertNotIn(str(self.root), json.dumps(report))
        self.assertNotIn('pid', json.dumps(report))
        self.assertNotIn('ninja_ns', json.dumps(report))
        with self.assertRaisesRegex(RuntimeError, 'series complete'):
            self.invoke(resume=True)

    def test_evidence_modified(self):
        self.invoke(stop=1)
        (self.out / 'trial-001/jobs.json').write_text('{}')
        with self.assertRaisesRegex(RuntimeError, 'counts changed'):
            self.invoke(resume=True)

    def test_missing_activity_or_replaced_stop(self):
        self.invoke(stop=1)
        (self.out / 'trial-000/stop.json').write_text('{"exit": 1}')
        with self.assertRaisesRegex(RuntimeError, 'trial evidence changed'):
            self.invoke(resume=True)

    def test_missing_alias(self):
        self.invoke(stop=0)
        (self.out / 'driver/bin/clang++').unlink()
        with self.assertRaises(FileNotFoundError):
            self.invoke(resume=True)

    def test_interrupted_tree(self):
        self.invoke(stop=0)
        self.tree.mkdir()
        marker = self.tree / 'guard'
        marker.write_text('do not remove')
        with self.assertRaisesRegex(RuntimeError, 'interrupted'):
            self.invoke(resume=True)
        self.assertEqual(marker.read_text(), 'do not remove')

    def test_product_difference(self):
        self.modified = True
        with self.assertRaisesRegex(RuntimeError, 'product mismatch'):
            self.invoke()
        self.assertTrue(self.tree.exists())
        self.assertIn('bin/clang-23', forge.read_manifest(self.out / 'trial-001/differences.json'))
        self.assertFalse((self.out / 'counters.json').exists())

    def test_nested(self):
        self.nested = True
        with self.assertRaisesRegex(RuntimeError, 'descendant'):
            self.invoke()
        self.assertTrue(self.tree.exists())
        records = forge.read_manifest(self.out / 'trial-001/jobs.json')
        self.assertEqual(counters.totals(records)['all']['jobs_with_child_time'], 2)
        self.assertFalse((self.out / 'counters.json').exists())


if __name__ == '__main__':
    unittest.main()
