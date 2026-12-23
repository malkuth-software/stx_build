"""Check stx-fences on small functions whose prices can be worked by hand.

Arm budget: two starts a tick, one memory start, one multiply start. A load
takes 8 ticks, a store 2, a multiply 3, everything else 1. Starts never go
backward. Each expected row is incoming order, then best order, under one
release. The comments give the start of each operation.
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL=sys.argv.pop(1) if len(sys.argv)>1 else 'stx-fences'
LEAF='''
define i32 @leaf(ptr %p) noinline nounwind willreturn memory(argmem: read) {
  %v = load i32, ptr %p
  ret i32 %v
}
'''
COLD='cold:\n  ret i32 0\n'


def run(*args,text,counts=None,bounds=None):
    with tempfile.TemporaryDirectory() as folder:
        root=Path(folder)
        (root/'in.ll').write_text(text)
        command=[TOOL,root/'in.ll',*args]
        if counts is not None:
            (root/'counts').write_text(''.join(f'{f} {b} {n}\n' for f,b,n in counts))
            command.append(root/'counts')
        if bounds is not None:
            (root/'bounds').write_text(bounds)
            command+=['--callees',root/'bounds']
        return subprocess.run(command,capture_output=True,text=True,check=True).stdout


def study(text,counts,**more):
    return json.loads(run('--detail',text=text,counts=counts,**more))


def prices(result,release):
    row=result['releases'][release]
    assert row['release_accounting_lower_bound']<=row['release_accounting_best_order']
    return (row['today_accounting_incoming_order'],row['release_accounting_incoming_order'],
            row['release_accounting_best_order'])


def rows(result):
    found={}
    for row in result['fences']:
        kind,who,basis,file,line,_,other,partner=row['key'].split('\t')
        found[kind,who]=dict(basis=basis,file=file,line=line,other=other,partner=partner,**row)
    return found


class Fences(unittest.TestCase):
    def test_today(self):
        # load 0, add 8, load 8, add 16, ret 17. Best: loads at 0 and 1.
        text='''define i32 @f(ptr %p, ptr %q) {
  %l = load i32, ptr %p
  %u = add i32 %l, 1
  %m = load i32, ptr %q
  %v = add i32 %u, %m
  ret i32 %v
}'''
        result=study(text,[(0,0,5)])
        self.assertEqual(prices(result,'today'),(90,90,55))
        self.assertEqual(result['published_model'],[90,55])
        self.assertEqual(result['releases']['today']['window_sizes'],[[4,5]])
        self.assertEqual(result['releases']['today']['ticks_proved_optimal'],55)

    def test_alias_proved(self):
        # store 0, load 2, add 10, ret 11. Apart: load 1. Best: load 0.
        text='''define i32 @f(ptr noalias %p, ptr noalias %q, i32 %x) {
  store i32 %x, ptr %p
  %l = load i32, ptr %q
  %v = add i32 %l, 1
  ret i32 %v
}'''
        result=study(text,[(0,0,1)])
        self.assertEqual(prices(result,'today'),(12,12,12))
        self.assertEqual(prices(result,'alias_proved'),(12,11,10))
        self.assertEqual(rows(result)['load_after_store','compiler']['saving'],1)
        self.assertEqual(rows(result)['load_after_store','compiler']['accounting'],1)

    def test_alias_ceiling(self):
        # The same work, but the two pointers may overlap.
        text='''define i32 @f(ptr %p, ptr %q, i32 %x) !dbg !4 {
  store i32 %x, ptr %p, !dbg !7
  %l = load i32, ptr %q, !dbg !8
  %v = add i32 %l, 1
  ret i32 %v
}
!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.c", directory: "")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "f", scope: !1, file: !1, line: 1, type: !5, unit: !0, spFlags: DISPFlagDefinition)
!5 = !DISubroutineType(types: !6)
!6 = !{null}
!7 = !DILocation(line: 11, column: 1, scope: !4)
!8 = !DILocation(line: 12, column: 1, scope: !4)
'''
        result=study(text,[(0,0,3)])
        self.assertEqual(prices(result,'alias_proved'),(36,36,36))
        self.assertEqual(prices(result,'alias_all_may'),(36,33,30))
        self.assertTrue(result['releases']['alias_all_may']['ceiling'])
        row=rows(result)['load_after_store','person']
        self.assertEqual((row['file'],row['line'],row['partner'],row['saving']),('a.c','12','11',3))

    def test_must_alias_stays(self):
        text='''define i32 @f(ptr %p, i32 %x, i64 %y) {
  store i64 %y, ptr %p
  %l = load i32, ptr %p
  %v = add i32 %l, 1
  ret i32 %v
}'''
        self.assertEqual(prices(study(text,[(0,0,1)]),'everything'),(12,12,12))

    def test_known_call(self):
        # Today: 3+3, call 6, add 7, ret 8. The leaf needs 9 ticks of its own.
        # Released: mul 0, mul 3, call 3 to 13, add 13, ret 14, less 9.
        # Best: call 0 to 10, muls 1 and 4, add 10, ret 11, less 9.
        text=LEAF+'''define i32 @f(ptr %p, i32 %x) {
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  %r = call i32 @leaf(ptr %p)
  %s = add i32 %r, %b
  ret i32 %s
}'''
        result=study(text,[(1,0,1)])
        self.assertEqual(prices(result,'today'),(9,9,9))
        self.assertEqual(prices(result,'calls_known'),(9,6,3))
        self.assertEqual(prices(result,'calls_unknown'),(9,9,9))
        self.assertEqual(rows(result)['known_call_delay','compiler']['saving'],3)
        self.assertEqual(result['releases']['today']['window_sizes'],[[1,1],[2,1]])
        self.assertEqual(result['releases']['calls_known']['window_sizes'],[[4,1]])
        self.assertIn('unknown_from_call',result['releases']['today']['upper_bounds'])
        self.assertIn('known',result['releases']['calls_known']['upper_bounds'])

    def test_accounting_is_not_a_saving(self):
        # The call already comes first. Relaxing the rule cuts the price from
        # 9 to 3, and no order improves on it.
        text=LEAF+'''define i32 @f(ptr %p, i32 %x) {
  %r = call i32 @leaf(ptr %p)
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  %s = add i32 %r, %b
  ret i32 %s
}'''
        result=study(text,[(1,0,1)])
        self.assertEqual(prices(result,'calls_known'),(9,3,3))
        self.assertEqual(result['fences'],[])

    def test_unknown_call(self):
        # Today a call may already pass arithmetic, so 17 falls to 11. With no
        # drain the incoming order costs 14 and the best is still 11.
        text='''declare ptr @ext() nounwind
define i32 @f(i32 %x) {
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  %r = call ptr @ext()
  %l = load i32, ptr %r
  %s = add i32 %l, %b
  ret i32 %s
}'''
        result=study(text,[(0,0,1)])
        self.assertEqual(prices(result,'today'),(17,17,11))
        self.assertEqual(prices(result,'calls_unknown'),(17,14,11))
        self.assertEqual(result['fences'],[])

    def test_call_keeps_effects(self):
        # A store may not pass a call that could read it or never return.
        text='''declare void @ext()
define void @f(ptr noalias %p, i32 %x) {
  %a = mul i32 %x, %x
  call void @ext()
  store i32 %a, ptr %p
  ret void
}'''
        result=study(text,[(0,0,1)])
        for block in result['blocks']:
            for row in block['releases'].values():
                self.assertLess(row['order'].index(1),row['order'].index(2))

    def test_marker(self):
        # Today 6, marker 7, load 15, add 16, ret 17. Without the marker the
        # load starts at 3, and at 0 in the best order.
        text='''declare void @llvm.sideeffect()
define i32 @f(ptr %p, i32 %x) {
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  call void @llvm.sideeffect()
  %l = load i32, ptr %p
  %s = add i32 %l, %b
  ret i32 %s
}'''
        result=study(text,[(0,0,1)])
        self.assertEqual(prices(result,'today'),(17,17,17))
        self.assertEqual(prices(result,'markers'),(17,13,10))

    def branch(self,entry,hot):
        text=f'''define i32 @f(ptr %p, i32 %x) {{
entry:
{entry}
  br i1 %c, label %cold, label %hot
hot:
{hot}
{COLD}}}'''
        return study(text,[(0,0,10),(0,1,9),(0,2,1)])

    def test_branch(self):
        # Entry 2, hot 8, cold 1. Joining costs the same. Then the first
        # multiply starts at 0, the exit stays at 2 and the end falls to 8.
        result=self.branch('  %c = icmp eq i32 %x, 0','''  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  %s = add i32 %b, 1
  ret i32 %s''')
        self.assertEqual(prices(result,'today'),(93,93,93))
        self.assertEqual(prices(result,'branches'),(93,93,75))
        self.assertEqual(prices(result,'branches_every_exit'),(93,93,75))
        self.assertEqual(rows(result)['branch','compiler']['saving'],18)
        self.assertEqual(result['releases']['today']['window_sizes'],[[1,10],[3,9]])
        self.assertEqual(result['releases']['branches']['window_sizes'],[[1,1],[4,9]])

    def test_branch_charges_the_exit(self):
        # Entry 5, hot 14. Giving the one multiply slot to the hot path ends it
        # at 14 but makes the exit 6. Without that the end is 15.
        result=self.branch('  %m = mul i32 %x, %x\n  %c = icmp eq i32 %m, 0','''  %a = mul i32 %x, 3
  %b = mul i32 %a, %x
  %d = mul i32 %b, %x
  %e = mul i32 %d, %x
  %s = add i32 %e, 1
  ret i32 %s''')
        self.assertEqual(prices(result,'today'),(177,177,177))
        self.assertEqual(prices(result,'branches'),(177,177,133))
        self.assertEqual(prices(result,'branches_every_exit'),(177,177,141))

    def test_late_test(self):
        # The address is not known to be valid, so the load stays below. If it
        # were valid the load would start at 0 and the end fall from 12 to 10.
        result=self.branch('  %c = icmp eq i32 %x, 0','''  %l = load i32, ptr %p
  %s = add i32 %l, 1
  ret i32 %s''')
        self.assertEqual(prices(result,'branches'),(111,111,111))
        self.assertEqual(rows(result)['late_test','person']['saving'],18)
        self.assertEqual(prices(result,'branches_valid_loads'),(111,111,93))

    def test_join(self):
        # Nine of ten visits must have come through the hot arm.
        text='''define i32 @f(i32 %x) {
entry:
  %c = icmp eq i32 %x, 0
  br i1 %c, label %cold, label %hot
hot:
  br label %end
cold:
  br label %end
end:
  %v = phi i32 [ 1, %hot ], [ 2, %cold ]
  ret i32 %v
}'''
        result=study(text,[(0,0,10),(0,1,9),(0,2,1),(0,3,10)])
        flows=[row['flow'] for row in result['traces'] if row['release']=='branches']
        self.assertEqual(flows,[[10,9,9]])
        self.assertEqual(result['block_visits_needing_a_copy'],9)
        flows=[row['flow'] for row in result['traces'] if row['release']=='branches_without_copies']
        self.assertEqual(flows,[[10,9]])
        self.assertEqual(result['releases']['branches']['today_accounting_incoming_order'],
                         result['releases']['today']['today_accounting_incoming_order'])

    def test_joining_visits_keep_their_trace(self):
        # Half the visits reach the merge another way. They still run on into
        # the hot arm below it, so both groups gain what test_branch gains.
        text='''define i32 @f(i32 %x, i32 %y) {
entry:
  %e = icmp eq i32 %y, 0
  br i1 %e, label %left, label %right
left:
  br label %end
right:
  br label %end
end:
  %c = icmp eq i32 %x, 0
  br i1 %c, label %cold, label %hot
hot:
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  %s = add i32 %b, 1
  ret i32 %s
cold:
  ret i32 0
}'''
        result=study(text,[(0,0,10),(0,1,5),(0,2,5),(0,3,10),(0,4,10)])
        for release,expected in (('branches',[[5,5],[10,5,5,5]]),('branches_without_copies',[[10,5],[10,10]])):
            flows=[row['flow'] for row in result['traces'] if row['release']==release]
            self.assertEqual(sorted(flows,key=len),expected)
            row=result['releases'][release]
            self.assertEqual(row['today_accounting_incoming_order'],result['releases']['today']['today_accounting_incoming_order'])

    def test_long_chain(self):
        # A trace stops at 32 blocks and the rest starts another. No visit is lost.
        body=''.join(f'b{k}:\n  %c{k} = icmp eq i32 %x, {k}\n  br i1 %c{k}, label %out, label %b{k+1}\n' for k in range(1,70))
        text='define i32 @f(i32 %x) {\n  br label %b1\n'+body+'b70:\n  ret i32 1\nout:\n  ret i32 0\n}'
        result=study(text,[(0,k,100-k) for k in range(71)]+[(0,71,30)])
        for row in result['releases'].values():
            self.assertEqual(row['today_accounting_incoming_order'],
                             result['releases']['today']['today_accounting_incoming_order'])
        lengths=[len(row['blocks']) for row in result['traces'] if row['release']=='branches']
        self.assertEqual(sorted(lengths),[7,32,32])

    def test_registers(self):
        # Eight values are live. The second load needs a ninth until the first
        # is consumed, so it waits: 24. Without a limit it starts at 1: 17.
        text='''define i32 @f(ptr %p, ptr %a, i32 %b, i32 %c, i32 %d, i32 %e, i32 %f, i32 %g) {
  %l = load i32, ptr %p
  %s = add i32 %l, %b
  %y = load i32, ptr %a
  %r1 = add i32 %s, %y
  %ai = ptrtoint ptr %a to i32
  %r2 = add i32 %r1, %ai
  %r3 = add i32 %r2, %c
  %r4 = add i32 %r3, %d
  %r5 = add i32 %r4, %e
  %r6 = add i32 %r5, %f
  %r7 = add i32 %r6, %g
  ret i32 %r7
}'''
        result=study(text,[(0,0,1)])
        self.assertEqual(prices(result,'today'),(24,24,24))
        self.assertEqual(prices(result,'registers'),(24,24,17))
        self.assertTrue(result['releases']['registers']['ceiling'])

    def test_together(self):
        # Entry 5, hot 7, cold 1. Joined: call and store 0, compare 1, branch
        # 2, then 3+3+1. Best: the first multiply starts at 0.
        text='''declare i32 @ext(i32) nounwind willreturn memory(none)
define i32 @f(ptr %p, i32 %x) {
entry:
  store i32 %x, ptr %p
  %r = call i32 @ext(i32 %x)
  %c = icmp eq i32 %r, 0
  br i1 %c, label %cold, label %hot
hot:
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  ret i32 %b
cold:
  ret i32 0
}'''
        result=study(text,[(0,0,10),(0,1,9),(0,2,1)])
        self.assertEqual(prices(result,'today'),(114,114,114))
        self.assertEqual(prices(result,'alias_calls'),(114,94,94))
        self.assertEqual(prices(result,'alias_calls_branches'),(114,94,67))
        self.assertEqual(prices(result,'everything'),(114,94,67))

    def test_repeated_load(self):
        # 19 ticks with the second load, 11 without.
        text='''declare void @ext() nounwind
define i32 @f(ptr %p) {
  %a = load i32, ptr %p
  call void @ext()
  %b = load i32, ptr %p
  %s = add i32 %a, %b
  ret i32 %s
}'''
        row=rows(study(text,[(0,0,2)]))['repeated_load','person']
        self.assertEqual((row['saving'],row['basis'],row['detail']),(16,'work','call ext'))

    def test_bounds(self):
        # The leaf: 9 ticks, 2 issue slots, and an upper cost of 9.
        # The loop has no upper cost. Its shortest path runs both blocks once.
        text=LEAF+'''define i32 @loop(i32 %n) {
entry:
  br label %body
body:
  %i = phi i32 [ 0, %entry ], [ %j, %body ]
  %j = add i32 %i, 1
  %c = icmp eq i32 %j, %n
  br i1 %c, label %end, label %body
end:
  ret i32 %j
}'''
        self.assertEqual(run('--bounds',text=text).splitlines(),['leaf 9 9 2 9','loop 5 3 5 0'])

    def test_callee_from_another_module(self):
        text='''declare i32 @far(ptr) nounwind willreturn memory(argmem: read)
define i32 @f(ptr %p, i32 %x) {
  %a = mul i32 %x, %x
  %b = mul i32 %a, %x
  %r = call i32 @far(ptr %p)
  %s = add i32 %r, %b
  ret i32 %s
}'''
        self.assertEqual(prices(study(text,[(0,0,1)],bounds='far 9 9 2 9\n'),'calls_known'),(9,6,3))

    def test_repeatable(self):
        text=LEAF+'define i32 @f(ptr %p) {\n  %r = call i32 @leaf(ptr %p)\n  ret i32 %r\n}'
        first=run('--detail',text=text,counts=[(0,0,1),(1,0,1)])
        self.assertEqual(first,run('--detail',text=text,counts=[(0,0,1),(1,0,1)]))


if __name__=='__main__': unittest.main()
