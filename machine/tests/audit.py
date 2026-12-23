"""Portable independent checks with no compiler build required."""
import copy
import itertools
from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))

from audit import compare,same_input,verify
from selector import nominate
from whole import clock
from reuse import keys


def control():
    ops=[dict(site=i,service=k,ticks=t,prior=p,strong=p,wait=p,predicate=False,
              physical=[],classes=[],opcode=o)
         for i,(k,t,p,o) in enumerate(((3,[4,8,300],0,'read'),
                                      (3,[4,8,300],0,'read'),
                                      (0,[1,1,1],2,'use')))]
    return dict(id=5,n=3,status='priced',details=dict(ops=ops,function='kernel'),screen='accepted',
                actual=[0,1,2],predicate=0,line=128,target_line=64)


class ClockChecks(unittest.TestCase):
    def test_mixed_latency(self):
        b=control()
        t=copy.deepcopy(b)
        t['actual']=[1,0,2]
        d=compare('arm64',b,b['actual'],t['actual'])
        self.assertEqual((d['low_finish'],d['high_finish'],d['worst_finish']),(-1,-1,1))
        self.assertFalse(nominate('arm64',b,t))

    def test_predicate(self):
        b=control()
        b['details']['ops'][0]['ticks']=[4,4,4]
        b['predicate']=2
        b['details']['ops'][1]['predicate']=True
        t=copy.deepcopy(b)
        t['actual']=[1,0,2]
        self.assertTrue(nominate('arm64',b,t))
        self.assertFalse(nominate('arm64',t,b))
        self.assertFalse(nominate('x86_64',b,t))

    def test_matching(self):
        b=control()
        t=copy.deepcopy(b)
        t['details']['ops'][1]['physical']=[dict(name='EFLAGS',read=True,implicit=True,**{'def':False},tied=False)]
        self.assertFalse(same_input(b,t))
        self.assertFalse(nominate('arm64',b,t))
        self.assertEqual(keys(b)[0],keys(t)[0])
        self.assertNotEqual(keys(b)[1],keys(t)[1])
        t=copy.deepcopy(b)
        t['details']['ops'][0]['ticks'][2]=301
        self.assertNotEqual(keys(b)[0],keys(t)[0])
        self.assertFalse(same_input(b,t))

    def test_invalid_orders(self):
        b=control()
        for order in ([0,2,1],[0,1,1],[2,1,0],[0,1],[0,1,3]):
            with self.assertRaises(ValueError): verify(b,order)
        b['details']['ops'][2]['strong']=0
        with self.assertRaises(ValueError): verify(b,b['actual'])

    def test_weak_edge(self):
        b=control()
        b['details']['ops'][1]['prior']=1
        verify(b,[1,0,2])
        with self.assertRaises(ValueError): verify(b,[1,0,2],True)

    def test_small_grid(self):
        b=control()
        b['details']['ops'][0]['ticks']=[1,2,3]
        b['details']['ops'][1]['ticks']=[1,2,3]
        b['details']['ops'][1]['predicate']=True
        b['predicate']=2
        for arch in ('arm64','x86_64'):
            for order in itertools.permutations(range(3)):
                if order.index(1)>order.index(2): continue
                d=compare(arch,b,b['actual'],order)
                diffs=[]
                for a,c in itertools.product(range(1,4),repeat=2):
                    g=copy.deepcopy(b)
                    for i,t in enumerate((a,c)): g['details']['ops'][i]['ticks']=[t,t,t]
                    first=clock(arch,g,b['actual'])
                    second=clock(arch,g,order)
                    diffs.append(tuple(y-x for x,y in zip(first,second)))
                self.assertEqual(tuple(map(max,zip(*diffs))),(d['worst_finish'],d['worst_predicate']))


if __name__=='__main__':
    unittest.main()
