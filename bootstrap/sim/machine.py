"""One memory system, two kinds of core, and one program with marked stages.

gem5 -r -d OUT machine.py inorder|ooo|atomic PROGRAM ARGS...

Runs quickly up to the first mark, with the caches filled as it goes, then
switches to the measured core. Statistics are written and cleared at every
mark, so stats.txt holds one section for each stage. A program without marks
is measured whole with --whole.
"""
import argparse
import m5
from m5.objects import *

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--isa',choices=('arm','x86'),default='arm')
p.add_argument('--whole',action='store_true')
p.add_argument('core',choices=('inorder','ooo','atomic'))
p.add_argument('program',nargs=argparse.REMAINDER)
a=p.parse_args()
kinds={'arm':{'inorder':ArmMinorCPU,'ooo':ArmO3CPU,'atomic':ArmAtomicSimpleCPU},
       'x86':{'inorder':X86MinorCPU,'ooo':X86O3CPU,'atomic':X86AtomicSimpleCPU}}[a.isa]


class Level1(Cache):
    size='32KiB'; assoc=8; tag_latency=1; data_latency=2; response_latency=1; mshrs=8; tgts_per_mshr=16


class Level2(Cache):
    size='1MiB'; assoc=16; tag_latency=8; data_latency=8; response_latency=4; mshrs=24; tgts_per_mshr=16


fast=not a.whole and a.core!='atomic'
first='atomic' if fast or a.core=='atomic' else a.core
system=System(mem_mode='atomic' if first=='atomic' else 'timing',mem_ranges=[AddrRange('2GB')],cache_line_size=64)
system.clk_domain=SrcClockDomain(clock='1GHz',voltage_domain=VoltageDomain())
system.cpu=kinds[first](cpu_id=0)
system.icache=Level1(); system.dcache=Level1(); system.l2=Level2()
system.icache.cpu_side=system.cpu.icache_port; system.dcache.cpu_side=system.cpu.dcache_port
system.l2bus=L2XBar()
system.icache.mem_side=system.l2bus.cpu_side_ports; system.dcache.mem_side=system.l2bus.cpu_side_ports
system.l2.cpu_side=system.l2bus.mem_side_ports
system.membus=SystemXBar(); system.l2.mem_side=system.membus.cpu_side_ports
system.system_port=system.membus.cpu_side_ports
system.cpu.createInterruptController()
if a.isa=='x86':
    i=system.cpu.interrupts[0]
    i.pio=system.membus.mem_side_ports; i.int_requestor=system.membus.cpu_side_ports
    i.int_responder=system.membus.mem_side_ports
system.mem_ctrl=MemCtrl(dram=DDR4_2400_8x8(range=system.mem_ranges[0]),port=system.membus.mem_side_ports)
system.workload=SEWorkload.init_compatible(a.program[0])
process=Process(cmd=a.program,output='program.txt')
system.cpu.workload=process; system.cpu.createThreads()
if fast:
    system.measured=kinds[a.core](cpu_id=0,switched_out=True)
    system.measured.workload=process; system.measured.createThreads()
root=Root(full_system=False,system=system)
m5.instantiate()
marks=0
while True:
    e=m5.simulate()
    if e.getCause()!='m5_exit instruction encountered': break
    marks+=1
    if marks==1 and fast: m5.switchCpus(system,[(system.cpu,system.measured)])
    else: m5.stats.dump()
    m5.stats.reset()
print('stopped:',e.getCause(),'code',e.getCode(),'marks',marks)
