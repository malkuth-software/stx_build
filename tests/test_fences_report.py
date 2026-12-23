"""Check the merge and the table without LLVM."""
from pathlib import Path
import json
import sys
import tempfile
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import fences


def part(sizes,saving):
    ticks={fences.BEFORE:100,fences.SAME:90,fences.KEPT:85,fences.AFTER:80,fences.LEAST:80}
    row=dict(ceiling=False,visits=10,visits_reordered=5,ticks_proved_optimal=80,window_sizes=sizes,
             window_ends=dict(branch=3),upper_bounds=dict(known=[10,100]),**ticks)
    return dict(published_model=[100,97],shared_finder_after=80,releases=dict(today=row),
                fences=[dict(key='branch\tcompiler\torder\t/x/clang/lib/A.cpp\t7\t3\t\t0',visits=4,saving=saving,
                             accounting=0,strongest=saving,function=f'f{saving}',detail='')])


class Report(unittest.TestCase):
    def test_merge(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            (root/'00001.json').write_text(json.dumps(part([[1,2],[4,2]],5)))
            (root/'00002.json').write_text(json.dumps(part([[4,4]],9)))
            releases,rows,_,published,count=fences.merge(root)
        self.assertEqual((count,published),(2,[200,194]))
        self.assertEqual(releases['today']['ticks'][fences.AFTER],160)
        self.assertEqual(releases['today']['sizes'],{1:2,4:6})
        ranked=fences.fence_rows(rows)
        self.assertEqual((ranked[0]['saving'],ranked[0]['function'],ranked[0]['units']),(14,'f9',2))
        self.assertEqual(ranked[0]['place'],'clang/lib/A.cpp:7:3')

    def test_quantile(self):
        sizes={1:9,10:1}
        self.assertEqual(fences.quantile(sizes,.5,False),1)
        self.assertEqual(fences.quantile(sizes,.5,True),10)

    def test_source(self):
        self.assertEqual(fences.source('/a/llvm-x/llvm/include/llvm/ADT/B.h'),'llvm/include/llvm/ADT/B.h')
        self.assertEqual(fences.source('~/a/clang/lib/C.cpp'),'near clang/lib/C.cpp')
        self.assertEqual(fences.source('/a/b/other.h'),'other.h')


if __name__=='__main__': unittest.main()
