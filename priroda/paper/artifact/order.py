#!/usr/bin/env python3
"""Lower one bounded, read-only AArch64 kernel to Priroda and check real issue orders.

Input is the accompanying source, compiled unchanged by Clang. Only this
declared subset is accepted. This is not a general assembler rewriter.
The scorer is run only after the order and common allocation are frozen.
"""
import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import subprocess

HERE=Path(__file__).resolve().parent
TARGETS=('cortex-a53','cortex-a55','apple-m4')
LABELS=('a53','a55','m4')
# Five fixed argument registers and three caller-saved scratch slots.
SLOTS=(0,1,2,3,4,8,9,10)
REGISTER=re.compile(r'\b([wx])(\d+)\b')
FORMATS={
    'ldr': ('load',8,(0,5)), 'add': ('compute',1,(0,5,16)),
    'sub': ('compute',1,(0,5,16)), 'orr': ('compute',1,(0,5)),
    'mul': ('mul',3,(0,5,16)), 'madd': ('mul',3,(0,5,16,10)),
    'msub': ('mul',3,(0,5,16,10)), 'udiv': ('div',12,(0,5,16))}
RETURN=0xd65f03c0


def require(condition,reason):
    if not condition: raise ValueError(reason)


def run(cmd,body=None):
    p=subprocess.run(cmd,capture_output=True,text=True,input=body,timeout=180)
    if p.returncode or p.stderr:
        raise RuntimeError(f'{cmd}: {p.stderr[:550]}')
    return p.stdout


@dataclass(frozen=True)
class Site:
    word:int
    text:str
    op:str
    types:str
    regs:tuple
    shift:tuple


def decode(word,asm):
    op,tail=asm.split(maxsplit=1)
    require(op in FORMATS,'unsupported opcode '+asm)
    fields=FORMATS[op][2]
    matches=REGISTER.findall(tail)
    regs=tuple(int(x[1]) for x in matches)
    types=''.join(r for r,_ in matches)
    require(len(regs)==len(fields) and all(r<16 for r in regs),'unexpected register '+asm)
    require(all(((word>>s)&31)==r for s,r in zip(fields,regs)),'decoded bits '+asm)
    signature=REGISTER.sub(r'\1',tail).replace(' ','')
    allowed={'ldr':('x,[x]','w,[x]'),'orr':('w,w,#0x1','w,w,#1'),
             'madd':('w,w,w,w',),'msub':('w,w,w,w',)}
    require(signature in allowed.get(op,('w,w,w',)),'operand shape '+asm)
    return Site(word,asm,op,types,regs,fields)


def disassemble(obj):
    text=run(['llvm-objdump','-d',obj])
    records=[]
    for line in text.splitlines():
        m=re.fullmatch(r'\s*([a-f0-9]+):\s+([a-f0-9]{8})\s+(.+)',line)
        if m:
            require(int(m[1],16)==4*len(records),'noncontiguous section')
            records.append((int(m[2],16),' '.join(m[3].split())))
    require(1<len(records)<=30 and records[-1]==(RETURN,'ret'),'one bounded block with terminal ret required')
    return [decode(w,s) for w,s in records[:-1]]


def graph(code):
    # A write to Wn replaces Xn as well. Every register read must
    # identify the most recent producer, including pointer loads.
    scope={r:r for r in range(5)}
    width={r:'x' for r in range(5)}
    operands=[]
    for i,s in enumerate(code):
        args=[]
        for r,w in zip(s.regs[1:],s.types[1:]):
            require(r in scope and width[r]==w,'unexpected live-in or width')
            args.append(scope[r])
        operands.append(tuple(args))
        scope[s.regs[0]]=5+i
        width[s.regs[0]]=s.types[0]
    require(width[0]=='w','missing result')
    result=scope[0]
    used={result}
    for i in reversed(range(len(code))):
        if 5+i in used: used.update(operands[i])
    require(len(used)==5+len(code),'dead operation or unused input')
    return operands,result


def price(code,args,returned,engine):
    lines=['stx.flow.1','body issue 1 independent i iiiii']
    for s,uses in zip(code,args):
        kind,delay,_=FORMATS[s.op]
        lines.append(f'{kind} i {delay} '+' '.join(map(str,uses)))
    lines.append('end '+str(returned))
    model='\n'.join(lines)+'\n'
    report=json.loads(run([engine,'arm64','-','--verify'],model))
    order=report['order'] or list(range(len(code)))
    require(sorted(order)==list(range(len(code))) and report['verified'],'order')
    return model,report,order


def overlap(args,returned,order):
    # Gap zero is entry. A last read and a write in the same integer
    # instruction may reuse one register, including LDR without writeback.
    n=5+len(order)
    begin=[0]*n
    end=[0]*n
    done=set(range(5))
    for gap,k in enumerate(order,1):
        for v in args[k]:
            require(v in done,'violated true dependence')
            end[v]=gap
        begin[5+k]=gap
        done.add(5+k)
    end[returned]=len(order)+1
    require(all(x<y for x,y in zip(begin,end)),'empty lifetime')
    edges=[set() for _ in range(n)]
    for i in range(n):
        for j in range(i):
            if begin[i]<end[j] and begin[j]<end[i]:
                edges[i].add(j)
                edges[j].add(i)
    return edges


def assign(code,args,returned,old,new):
    # One greedy allocation over the union of both interference graphs.
    # The grader cannot select the order or the register assignment.
    a=overlap(args,returned,old)
    b=overlap(args,returned,new)
    neighbors=[x|y for x,y in zip(a,b)]
    assigned={r:r for r in range(5)}
    assigned[returned]=0
    missing=set(range(len(neighbors)))-assigned.keys()
    def priority(v):
        colors={assigned[i] for i in neighbors[v] if i in assigned}
        return -len(colors),-len(neighbors[v]),v
    while missing:
        v=min(missing,key=priority)
        occupied={assigned[i] for i in neighbors[v] if i in assigned}
        preferred=code[v-5].regs[0]
        available=[c for c in SLOTS if c not in occupied]
        require(available,'common allocation failed, no spill insertion')
        assigned[v]=preferred if preferred in available else available[0]
        missing.remove(v)
    for v,edges in enumerate(neighbors):
        require(all(assigned[v]!=assigned[u] for u in edges),'interference')
    return [assigned[i] for i in range(len(neighbors))]


def rewrite(site,registers):
    substitutions=iter(registers)
    def update(m): return m[1]+str(next(substitutions))
    text=REGISTER.sub(update,site.text)
    word=site.word
    for reg,shift in zip(registers,site.shift):
        word=(word&~(31<<shift))|(reg<<shift)
    return decode(word,text)


def validate(code,base,args,returned,order):
    read,answer=graph(code)
    require(len(code)==len(base) and sorted(order)==list(range(len(base))),'not a permutation')
    def original(v): return v if v<5 else 5+order[v-5]
    for k,i in enumerate(order):
        a,b=code[k],base[i]
        mask=sum(31<<s for s in b.shift)
        require(a.op==b.op and ((a.word^b.word)&~mask)==0,'changed service')
        require(tuple(map(original,read[k]))==args[i],'changed producer')
    require(original(answer)==returned,'changed return value')


def assemble(code,folder,variant):
    asm='\n'.join('  '+s.text for s in code)
    program='.text\n.globl issue_score\nissue_score:\n'+asm+'\n  ret\n'
    obj=folder/(variant+'.o')
    (folder/(variant+'.s')).write_text(program)
    run(['llvm-mc','-triple=aarch64-linux-gnu','-filetype=obj','-o',obj],program)
    decoded=disassemble(obj)
    require([s.word for s in decoded]==[s.word for s in code],'assembler changed words')
    return decoded


def grade(cpu,code):
    raw=run(['llvm-mca','-mtriple=aarch64','-mcpu='+cpu,'-iterations=1','-timeline',
             '-timeline-max-cycles=0','-json'],'\n'.join(s.text for s in code)+'\n')
    region,=json.loads(raw)['CodeRegions']
    timeline=region['TimelineView']['TimelineInfo']
    summary=region['SummaryView']
    issue=[r['CycleIssued'] for r in timeline]
    require(len(issue)==len(code)==summary['Instructions'],'timeline length')
    if cpu in TARGETS[:2]: require(issue==sorted(issue),'not in order')
    holes=max(issue)-min(issue)+1-len(set(issue))
    return dict(cycles=summary['TotalCycles'],issue=issue,empty_issue_cycles=holes,
                finish=[r['CycleExecuted'] for r in timeline])


def make(target,label,directory,engine,mach):
    folder=directory/label
    folder.mkdir()
    obj=folder/'stock.o'
    run(['clang++','--target=aarch64-unknown-linux-gnu','-mcpu='+target,'-O3',
         '-std=c++20','-nostdinc++','-ffreestanding','-c',HERE/'kernel.cpp','-o',obj])
    raw=disassemble(obj)
    uses,value=graph(raw)
    old=list(range(len(raw)))
    model,report,order=price(raw,uses,value,engine)
    (folder/'input.flow').write_text(model)
    names=assign(raw,uses,value,old,order)
    control=[rewrite(s,[names[i+5],*[names[x] for x in uses[i]]]) for i,s in enumerate(raw)]
    trial=[control[i] for i in order]
    require(sorted(s.word for s in control)==sorted(s.word for s in trial),'different machine words')
    arms={}
    for kind,items,sequence in [('stock',raw,old),('control',control,old),('scheduled',trial,order)]:
        decoded=assemble(items,folder,'reassembled-'+kind)
        validate(decoded,raw,uses,value,sequence)
        arms[kind]=dict(words=[f'{s.word:08x}' for s in decoded],assembly=[s.text for s in decoded])
        mach.extend(['.p2align 7',f'.globl _{label}_{kind}',f'_{label}_{kind}:'])
        mach.extend(f'  .long 0x{s.word:08x}' for s in decoded)
        mach.append('  .long 0xd65f03c0')
    record=dict(target=target,label=label,price=report,order=order,registers=names,variants=arms)
    (folder/'frozen.json').write_text(json.dumps(record,indent=2)+'\n')
    return record


def main(a):
    d=a.out.resolve()
    d.mkdir(exist_ok=False)
    mach=['.text']
    records=[make(t,l,d,a.engine,mach) for t,l in zip(TARGETS,LABELS)]
    (d/'run.s').write_text('\n'.join(mach)+'\n')
    for record in records:
        for arm in record['variants'].values():
            code=[decode(int(w,16),t) for w,t in zip(arm['words'],arm['assembly'])]
            arm['models']={cpu:grade(cpu,code) for cpu in TARGETS}
        p=record['price']
        print(record['target'],p['before'],p['after'],record['order'])
        for cpu in TARGETS:
            print(' ',cpu,[(arm['models'][cpu]['cycles'],arm['models'][cpu]['empty_issue_cycles'])
                           for arm in record['variants'].values()])
    data=dict(clang=run(['clang++','--version']).splitlines()[0],
              mca=run(['llvm-mca','--version']).splitlines()[0],records=records)
    (d/'orders.json').write_text(json.dumps(data,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('out',type=Path)
    p.add_argument('--engine',default='stx-hierarchy')
    main(p.parse_args())
