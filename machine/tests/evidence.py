"""Validate public counts, summaries and the distinction between model and observations."""
import json
from pathlib import Path
import sys
from statistics import median
import unittest

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))

from corpus import ARCHES,UNITS
from runtime import summarize


def read(name):
    return json.loads((ROOT/'evidence'/(name+'.json')).read_bytes())


class Evidence(unittest.TestCase):
    def test_survey(self):
        survey=read('survey')
        selection=read('selection')
        whole=read('whole')
        reuse=read('reuse')
        for arch in ARCHES:
            r=survey[arch]
            n=r['totals']
            applied=selection[arch]
            changed=r['comparisons']['changed_vs_llvm']
            self.assertEqual(sum(r['status'].values()),n['regions'])
            self.assertEqual(sum(r['screen'].values()),r['status']['priced'])
            self.assertLessEqual(n['priced_memory'],n['matched_priced'])
            self.assertEqual(n['matched_priced'],r['status']['priced'])
            self.assertEqual(sum(r['alias_queries'].values()),r['inventory']['may'])
            self.assertEqual(n['order_checked'],n['trial_order_checked'])
            self.assertEqual([x['unit'] for x in r['units']],list(UNITS))
            self.assertEqual(sum(x['changed'] for x in r['units']),n['changed'])
            self.assertEqual(changed['compared'],n['changed'])
            self.assertLessEqual(changed['requires_mixed_test'],changed['nominal_win_but_exposed'])
            self.assertEqual(applied['regions'],n['regions'])
            self.assertEqual(applied['robust_pareto'],changed['robust_pareto'])
            self.assertEqual(applied['compared'],applied['robust_pareto'])
            self.assertEqual(applied['some_regression'],0)
            self.assertLessEqual(applied['hits']+applied['evictions'],applied['queries'])
            self.assertLessEqual(applied['queries'],n['matched_priced'])
            self.assertEqual(whole[arch]['priced'],n['matched_priced'])
            for metric in ('finish','predicate'):
                benefit=applied[metric+'_ticks_before']-applied[metric+'_ticks_after']
                self.assertEqual(benefit,whole[arch]['stock_'+metric]-whole[arch]['selected_'+metric])
            for table in reuse[arch].values():
                self.assertEqual(table['seen'],n['matched_priced'])
                self.assertEqual(table['gain'],applied['compared'])
                self.assertEqual(sum(v for k,v in table.items() if k.startswith('nominated_')),table['nominated'])
            times=r['timing']['priced']
            ns=times['ns']
            self.assertEqual(ns['picks']['sum']-ns['clock']['sum'],times['adjusted_pick_ns'])

    def test_native(self):
        for name in ('native-arm64','native-linux'):
            data=read(name)['results']
            self.assertEqual(data['stock'],data['apply'])
            self.assertEqual(data['stock']['passed'],1032768)
        for target,item in read('controls').items():
            self.assertTrue(item['observers_equal'] and item['quiet_equal'] and item['invalid_line_refused'])
            row,=[w for w in item['windows'] if w.get('kernel')=='choose_path']
            d=row['actual_vs_stock']
            self.assertLess(d['predicate_after'],d['predicate_before'])

    def test_reload(self):
        control=read('reload-check')
        self.assertEqual(len(control['same_input']),4)
        self.assertEqual(control['tests']['untouched'],control['tests']['carry_size'])
        for job in read('reload'):
            self.assertGreater(job['stock']['copy_size_edge'],0)
            self.assertEqual(job['size'].get('copy_size_edge',0),0)
        aa=read('cost-aa')
        for field,summary in aa['combined'].items():
            values=list(aa['observations'].values())
            ratios=[]
            for pair in zip(*values,strict=True):
                x=sum(t['default'][field] for t in pair)
                y=sum(t['use_aa'][field] for t in pair)
                ratios.append(100*(y/x-1))
            self.assertEqual(round(median(ratios),4),summary['median_pct'])

    def test_quiet(self):
        for name in ('quiet','quiet-lazy'):
            data=read(name)
            self.assertEqual(data['outputs_verified'],data['rounds']*len(data['units'])*len(data['modes'])*2)
            for s in data['summaries'].values():
                self.assertEqual(len(s['rounds']),data['rounds'])
                for key,entry in s['comparisons'].items():
                    changed,original=key.split('_over_')
                    for counter,percent in entry.items():
                        ratios=[100*(r[changed][counter]/r[original][counter]-1) for r in s['rounds']]
                        self.assertEqual(round(median(ratios),4),percent['median_pct'])
                        self.assertEqual(round(min(ratios),4),percent['min_pct'])
                        self.assertEqual(round(max(ratios),4),percent['max_pct'])

    def test_program(self):
        runtime=read('runtime')
        self.assertTrue(runtime['artifacts_equal'] and runtime['diagnostics_equal'])
        self.assertEqual(runtime['units'],len(UNITS))
        self.assertEqual(runtime['changed_objects'],12)
        all_rows=[]
        for name,rows in runtime['observations'].items():
            self.assertEqual(len(rows),runtime['paired_rounds'])
            self.assertEqual(summarize(rows),runtime['summary'][name])
        for pair in zip(*runtime['observations'].values(),strict=True):
            sums={}
            for m in ('stock','selected'):
                sums[m]={k:sum(row[m][k] for row in pair) for k in pair[0][m]}
            all_rows.append(sums)
        self.assertEqual(summarize(all_rows),runtime['combined'])

    def test_private_paths(self):
        for f in (ROOT/'evidence').glob('*.json'):
            raw=f.read_text()
            for marker in ('/Users/','/home/','/Volumes/','/private/','/tmp/','file://','_Z','0x'):
                self.assertNotIn(marker,raw,f.name)


if __name__=='__main__':
    unittest.main()
