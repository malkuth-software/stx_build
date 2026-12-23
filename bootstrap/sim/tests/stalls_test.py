"""Checks stalls.py on two tiny traces whose charges are worked out by hand.

python3 tests/stalls_test.py   (light: a few lines of trace, no simulator)
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent.parent

# In order. A load (issued 361, back at 371) and an add that reads it.
# Cycles 360..375: 360 front end (the load reaches Execute at 361), 361 and
# 371 issue, 362..370 the add waits on the load, 372..375 drain.
MINOR="""\
 359000: global: MinorTrace: inputIndex=0 havePC=1 predictionSeqNum=1 insts=(0/1.1/1/1,0/1.1/1/2)
 361000: system.measured.execute: MinorInst: id=0/1.1/1/1.1 addr=0x400740 inst="  ldr   x2, [x1]" class=MemRead flags="IsInteger IsLoad" srcRegs=r1 destRegs=r2 extMachInst=
 371000: system.measured: T0 : 0x400740 @begin+0    :   ldr   x2, [x1]           : MemRead :  D=0x0000000000000001 A=0x441000
 371000: system.measured.execute: MinorInst: id=0/1.1/1/2.2 addr=0x400744 inst="  add   x3, x2, #1" class=IntAlu flags="IsInteger" srcRegs=r2 destRegs=r3 extMachInst=
 374000: system.measured: T0 : 0x400744 @begin+4    :   add   x3, x2, #1         : IntAlu :  D=0x0000000000000002
"""
MINOR_WANT={'cycles':16,'working':2,'stalled':14,
            'kinds':{'dependency':9,'drain':4,'front end':1}}

# In order, a store that cannot leave (issued 361, committed 400), a subs
# done at 365 that commits behind it at 401, and an add that reads the subs.
# 360 front end, 363-364 the add waits on the subs, 365-399 on the store
# (full queue), 400 on the subs again (the store has left; the subs commits
# next), 402-405 drain.
QUEUE="""\
 359000: global: MinorTrace: inputIndex=0 havePC=1 predictionSeqNum=1 insts=(0/1.1/1/1,0/1.1/1/2)
 359000: global: MinorTrace: inputIndex=0 havePC=1 predictionSeqNum=1 insts=(0/1.1/1/3,-)
 361000: system.measured.execute: MinorInst: id=0/1.1/1/1.1 addr=0x400740 inst="  str   x2, [x1]" class=MemWrite flags="IsInteger IsStore" srcRegs=r1,r2 destRegs= extMachInst=  
 362000: system.measured.execute: MinorInst: id=0/1.1/1/2.2 addr=0x400744 inst="  subs   x0, x0, #1" class=IntAlu flags="IsInteger" srcRegs=r0 destRegs=r0 extMachInst=  
 400000: system.measured: T0 : 0x400740 @begin+0    :   str   x2, [x1]           : MemWrite :  D=0x0000000000000001 A=0x441000
 401000: system.measured: T0 : 0x400744 @begin+4    :   subs   x0, x0, #1        : IntAlu :  D=0x0000000000000002
 401000: system.measured.execute: MinorInst: id=0/1.1/1/3.3 addr=0x400748 inst="  add   x1, x0, #1" class=IntAlu flags="IsInteger" srcRegs=r0 destRegs=r1 extMachInst=  
 404000: system.measured: T0 : 0x400748 @begin+8    :   add   x1, x0, #1         : IntAlu :  D=0x0000000000000003
"""
QUEUE_WANT={'cycles':46,'working':3,'stalled':43,
            'kinds':{'full queue':35,'drain':4,'dependency':3,'front end':1}}

# Out of order, the same two instructions. With a commit lag of 2, the cycle
# c without a commit looks at c-2: 360-361 not fetched (front end), 362-364
# fetched, not dispatched (front end), 365 dispatched, not issued (issue),
# 366-379 the load's access, back at 378 (load L2, 14 cycles); 382-383 drain.
O3="""\
O3PipeView:fetch:360000:0x00400744:0:2:  add   x3, x2, #1
O3PipeView:decode:361000
O3PipeView:rename:362000
O3PipeView:dispatch:363000
O3PipeView:issue:378000
O3PipeView:complete:379000
O3PipeView:retire:381000:store:0
O3PipeView:fetch:360000:0x00400740:0:1:  ldr   x2, [x1]
O3PipeView:decode:361000
O3PipeView:rename:362000
O3PipeView:dispatch:363000
O3PipeView:issue:364000
O3PipeView:complete:365000
O3PipeView:retire:380000:store:0
 380000: system.measured: T0 : 0x400740 @begin+0    :   ldr   x2, [x1]           : MemRead :  D=0x0000000000000001 A=0x441000
 381000: system.measured: T0 : 0x400744 @begin+4    :   add   x3, x2, #1         : IntAlu :  D=0x0000000000000002
"""
O3_WANT={'cycles':24,'working':2,'stalled':22,
         'kinds':{'load L2':14,'front end':5,'drain':2,'issue':1}}
REGISTERS={'0x400740/0':[['r1'],['r2']],'0x400744/0':[['r2'],['r3']]}


def run(core,trace,start,end,extra):
    with tempfile.TemporaryDirectory() as d:
        d=Path(d)
        (d/'simout.txt').write_text(f'mark 1 tick {start}\nmark 2 tick {end}\n')
        (d/'registers.json').write_text(json.dumps(REGISTERS))
        args=[sys.executable,'-B',HERE/'stalls.py',core,'--marks',d/'simout.txt','--out',d/'out.json',*extra]
        if core=='o3': args+=['--registers',d/'registers.json']
        p=subprocess.run([str(x) for x in args],input=trace,capture_output=True,text=True)
        if p.returncode: raise SystemExit(p.stderr)
        return json.loads((d/'out.json').read_text())


def check(name,got,want):
    bad=[k for k in want if got[k]!=want[k]]
    print(name,'ok' if not bad and got['adds up'] else f'WRONG {[(k,got[k],want[k]) for k in bad]}')
    return not bad and got['adds up']


if __name__=='__main__':
    good=check('in order',run('minor',MINOR,360000,376000,[]),MINOR_WANT)
    good&=check('in order, full queue',run('minor',QUEUE,360000,406000,[]),QUEUE_WANT)
    good&=check('out of order',run('o3',O3,360000,384000,['--lag','2']),O3_WANT)
    sys.exit(0 if good else 1)
