"""One memory system, three cores, and one program with marked stages.

gem5 -r -d OUT machine.py inorder|ooo2|ooo8|atomic PROGRAM ARGS...

inorder  gem5's Minor core as it comes: two instructions a cycle, in order.
ooo2     gem5's O3 core, two instructions a cycle at every stage, with Minor's
         functional units, latencies, memory ports and branch predictor.
ooo8     gem5's O3 core as it comes: eight a cycle, its own units.

Runs quickly up to the first mark, with the caches filled as it goes, then
switches to the measured core. Statistics are written and cleared at every
mark, so stats.txt holds one section for each stage. A program without marks
is measured whole with --whole.

--trace N turns on gem5's debug flags --flags from mark N to mark N+1. Give
gem5 --debug-file, which may be a pipe, to read the trace as it is written.
Each mark prints its tick.
"""
import argparse
import m5
from m5.objects import *

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--isa',choices=('arm','x86'),default='arm')
p.add_argument('--whole',action='store_true')
p.add_argument('--trace',type=int,default=0,help='mark that starts the trace')
p.add_argument('--flags',default='Exec',help='debug flags of the trace')
p.add_argument('core',choices=('inorder','ooo2','ooo8','atomic'))
p.add_argument('program',nargs=argparse.REMAINDER)
a=p.parse_args()
kinds={'arm':{'inorder':ArmMinorCPU,'ooo2':ArmO3CPU,'ooo8':ArmO3CPU,'atomic':ArmAtomicSimpleCPU},
       'x86':{'inorder':X86MinorCPU,'ooo2':X86O3CPU,'ooo8':X86O3CPU,'atomic':X86AtomicSimpleCPU}}[a.isa]


def minor_units():
    """Minor's units as O3 units: the same operation classes, counts and
    occupancy. Minor lets a reader issue before its source is ready, by the
    reader's own offset; O3 has one latency per producer. The latency taken is
    the one an integer reader sees (offset 2), which is also the offset of
    every Minor unit but the multiplier's and the memory port's."""
    groups={}
    for unit in MinorDefaultFUPool().funcUnits:
        names=tuple(str(o.opClass) for o in unit.opClasses.opClasses)
        if names in groups:
            groups[names].count+=1
            continue
        memory=any(n.startswith(('Mem','FloatMem')) for n in names)
        latency=1 if memory else max(1,int(unit.opLat)-2)
        pipelined=int(unit.issueLat)==1
        groups[names]=FUDesc(opList=[OpDesc(opClass=n,opLat=latency,pipelined=pipelined) for n in names],count=1)
    return FUPool(FUList=list(groups.values()))


def core(kind,**options):
    made=kinds[kind](**options)
    if kind=='ooo2':
        for stage in ('fetch','decode','rename','dispatch','issue','wb','commit','squash'):
            setattr(made,stage+'Width',2)
        # With two writebacks a cycle, a burst of finished work waits more
        # cycles than O3's wires hold by default (5), and gem5 stops. The
        # wires only bound how far ahead a stage may write; they add no delay.
        made.forwardComSize=40
        made.backComSize=40
        made.instQueues=[IQUnit(fuPool=minor_units())]
        # Minor issues one memory reference a cycle, and its store buffer
        # writes two stores a cycle.
        made.cacheLoadPorts=1
        made.cacheStorePorts=2
    return made


class Level1(Cache):
    size='32KiB'; assoc=8; tag_latency=1; data_latency=2; response_latency=1; mshrs=8; tgts_per_mshr=16


class Level2(Cache):
    size='1MiB'; assoc=16; tag_latency=8; data_latency=8; response_latency=4; mshrs=24; tgts_per_mshr=16


fast=not a.whole and a.core!='atomic'
first='atomic' if fast or a.core=='atomic' else a.core
system=System(mem_mode='atomic' if first=='atomic' else 'timing',mem_ranges=[AddrRange('2GB')],cache_line_size=64)
system.clk_domain=SrcClockDomain(clock='1GHz',voltage_domain=VoltageDomain())
system.cpu=core(first,cpu_id=0)
system.icache=Level1(); system.dcache=Level1(); system.l2=Level2()
system.icache.cpu_side=system.cpu.icache_port; system.dcache.cpu_side=system.cpu.dcache_port
system.l2bus=L2XBar()
system.icache.mem_side=system.l2bus.cpu_side_ports; system.dcache.mem_side=system.l2bus.cpu_side_ports
system.l2.cpu_side=system.l2bus.mem_side_ports
system.membus=SystemXBar(); system.l2.mem_side=system.membus.cpu_side_ports
system.system_port=system.membus.cpu_side_ports
system.cpu.createInterruptController()
# Nothing walks page tables here, but a core can take over another's MMU only
# from a connected walker port.
if a.isa=='arm': system.cpu.mmu.connectWalkerPorts(system.membus.cpu_side_ports,system.membus.cpu_side_ports)
if a.isa=='x86':
    i=system.cpu.interrupts[0]
    i.pio=system.membus.mem_side_ports; i.int_requestor=system.membus.cpu_side_ports
    i.int_responder=system.membus.mem_side_ports
system.mem_ctrl=MemCtrl(dram=DDR4_2400_8x8(range=system.mem_ranges[0]),port=system.membus.mem_side_ports)
system.workload=SEWorkload.init_compatible(a.program[0])
process=Process(cmd=a.program,output='program.txt')
system.cpu.workload=process; system.cpu.createThreads()
if fast:
    system.measured=core(a.core,cpu_id=0,switched_out=True)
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
    print('mark',marks,'tick',m5.curTick(),flush=True)
    if a.trace and marks in (a.trace,a.trace+1):
        for flag in a.flags.split(','):
            (m5.debug.flags[flag].enable if marks==a.trace else m5.debug.flags[flag].disable)()
print('stopped:',e.getCause(),'code',e.getCode(),'marks',marks)
