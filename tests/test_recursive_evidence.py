"""Sanity checks over the published, path-free evidence."""
import json
from pathlib import Path
import sys
import unittest

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'bench'))
from review_pairs import review

DATA=ROOT/'evidence'/'recursive'


def load(name):
    return json.loads((DATA/(name+'.json')).read_bytes())


class Evidence(unittest.TestCase):
    def test_per_level_sums_and_inclusive_accounting(self):
        for model in ('arm64','x86_64'):
            for run in ('base','guided'):
                report=load(model+'-'+run)
                data=report['weighted']
                self.assertEqual(data['before']-data['after'],data['micro']+data['group']+data['calls'])
                self.assertEqual(sum(report['depths'].values()),report['static']['visits'])
                self.assertEqual(len(report['call_graph']),len(report['workloads']))
                for k,v in data.items():
                    self.assertEqual(v,sum(r[k] for r in report['workloads']))
                for observed,sample in zip(report['call_graph'],report['workloads']):
                    self.assertEqual(observed['exclusive'],[sample['before'],sample['after']])
                    for direct,through in zip(observed['exclusive'],observed['expanded']):
                        self.assertAlmostEqual(direct,through,delta=max(1e-6,direct*1e-12))
            top=load(model+'-repeat')[0]
            self.assertEqual(top['visits'],load('probes-stock')['linear_steps'])
            self.assertEqual(top['entries'],load('probes-stock')['total']['getDecomposedIncludedLoc'])

    def test_counterfactuals(self):
        first=load('probes-stock')
        for name in ('caller','rolling','deeper','indexed'):
            record=load('probes-'+name)
            self.assertEqual(record['total']['getDecomposedIncludedLoc'],
                             first['total']['getDecomposedIncludedLoc'])
            self.assertEqual(record['linear_steps'],sum(v['linear_steps'] for v in record['observed'].values()))
        self.assertEqual(load('stock-visits')['total']['lookup'],load('caller-visits')['total']['lookup'])
        suite=load('clang-suites')
        self.assertEqual(suite['stock'],suite['trial'])
        self.assertFalse(suite['different'])
        self.assertTrue(load('product')['identical_executable'])

    def test_measured_jobs(self):
        for name in ('placement','held','confirm','merged','headers'):
            with self.subTest(name=name):
                report=review(DATA,name)
                self.assertEqual(report['rounds'],{'placement':4,'headers':24}.get(name,8))
                self.assertEqual(report['pairs'],{'placement':32,'held':168,'confirm':128,'merged':168,'headers':96}[name])


if __name__=='__main__': unittest.main()
