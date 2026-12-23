"""A call attributed to a child consumes that same share of its observed entries."""
import io
import json
import tempfile
from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from recursive import frame_cost,read_counts
from stx.rollup import condense,repeated,witness


class Composition(unittest.TestCase):
    def test_count_frame_pairs_locally(self):
        seen=[]
        child=dict(body=0,bindings=[],frames_before=dict(complete=True,pairs=[2,4]),
                   frames_after=dict(complete=True,pairs=[1,3]))
        self.assertEqual(frame_cost(child,seen),[[2,4],[1,3]])
        parent=dict(body=1,bindings=[[0,0],[2,0]],frames_before=dict(complete=True,pairs=[7,9]),
                    frames_after=dict(complete=True,pairs=[3,7]))
        self.assertEqual(frame_cost(parent,seen),[[3,1],[1,1]])
        unknown=dict(body=2,bindings=[],frames_before=dict(complete=False,pairs=None),
                     frames_after=dict(complete=False,pairs=None))
        self.assertEqual(frame_cost(unknown,seen),[None,None])
        with self.assertRaises(ValueError):
            frame_cost(dict(parent,body=3,bindings=[[0,2]]),seen)

    def test_move_reports_origins_and_neighbours(self):
        row=dict(order=[1,0,2,3],ops=['add','call','sub'],call_sites={'1':'helper'},
                 locations=[['main.cpp',j,3] for j in (2,4,8)],hits=4,label='f2.b7',
                 macro_saving=12,inherited=24,micro=23,groups=21,after=20,
                 peak_before=[3,0,0],peak_after=[2,0,0],opaque=1)
        result=witness(row)
        move,=result['moved_calls']
        self.assertEqual(move['target'],'helper')
        self.assertEqual(move['location'],['main.cpp',4,3])
        self.assertIsNone(move['previous'])
        self.assertEqual(move['following']['location'],['main.cpp',2,3])
        self.assertFalse(result['semantic_permission'])

    def test_per_workload_lower_bound_on_repeat_visits(self):
        # Ten visits on one entry. A second sample has 30 entries that
        # never execute the block. A third lacks an entry counter.
        entries=[{(12,3):1},{(12,3):30},{}]
        source=dict(unit=12,function=3,block=1,label='f3.b1',symbol='sample',
                    locations=[['',0,0],['table.hpp',37,2]],samples=[10,0,14],own_before=6)
        other=dict(source,block=2,label='f3.b2',samples=[2,1,0],own_before=20)
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'record'
            path.write_text(json.dumps(other)+'\n'+json.dumps(source)+'\n')
            row,=repeated(path,entries,1)
        self.assertEqual(row['repeated_work'],54)
        self.assertEqual(row['repeated_at_least'],9)
        self.assertEqual(row['entries'],31)
        self.assertEqual(row['location'],['table.hpp',37,2])

    def test_shared(self):
        counts={0:1,1:1,2:1,3:4}
        local={0:[1,1],1:[2,2],2:[2,2],3:[32,12]}
        edges={(0,1):1,(0,2):1,(1,3):2,(2,3):2}
        rows,owner,stats=condense(counts,local,edges)
        self.assertEqual(stats['depth'],3)
        self.assertEqual(stats['expanded'],[37,17])
        self.assertEqual(rows[owner[0]]['charge'],[37,17])
        self.assertEqual(rows[owner[3]]['charge'],[8,3])

    def test_component_with_two_external_visits(self):
        counts={0:1,1:5,2:3,3:6}
        local={0:[2,2],1:[25,20],2:[3,3],3:[12,6]}
        edges={(0,1):2,(1,2):3,(2,1):3,(2,3):6}
        rows,owner,stats=condense(counts,local,edges)
        self.assertEqual(owner[1],owner[2])
        self.assertEqual(stats['recursive_components'],1)
        self.assertEqual(rows[owner[1]]['entries'],2)
        self.assertEqual(rows[owner[1]]['charge'],[20,14.5])
        self.assertEqual(stats['expanded'],[42,31])

    def test_unobserved_entry_and_unsafe_match(self):
        counts={0:1,1:2,2:0}
        local={0:[4,3],1:[7,5],2:[2,2]}
        rows,owner,stats=condense(counts,local,{(0,1):3})
        self.assertEqual(stats['inconsistent'],1)
        self.assertEqual(stats['excluded_calls'],3)
        self.assertIsNone(rows[owner[2]]['charge'])
        self.assertEqual(stats['expanded'],[13,10])

    def test_deep(self):
        n=4000
        counts={i:1 for i in range(n)}
        local={i:[2,1] for i in range(n)}
        edges={(i,i+1):1 for i in range(n-1)}
        rows,owner,stats=condense(counts,local,edges)
        self.assertEqual(stats['depth'],4000)
        self.assertEqual(rows[owner[0]]['charge'],[8000,4000])

    def test_counter_identity(self):
        valid='stx.102.7\n# Func Hash:\n1\n# Num Counters:\n3\n# Counter Values:\n5\n4\n1\n\n'
        self.assertEqual(list(read_counts(io.StringIO(valid))),[(102,7,[5,4,1])])
        versions={}
        list(read_counts(io.StringIO(valid),versions))
        with self.assertRaises(ValueError):
            list(read_counts(io.StringIO(valid.replace('Hash:\n1','Hash:\n2')),versions))
        for broken in (valid+valid,valid[:-4],valid.replace('stx.102','unknown'),valid.replace('\n4\n','\n-4\n')):
            with self.assertRaises(ValueError): list(read_counts(io.StringIO(broken)))


if __name__=='__main__': unittest.main()
