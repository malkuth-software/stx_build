"""Post hoc scheduling controls for the LLVM 21.1.8 Cortex-A55 example."""
import argparse
import json
from pathlib import Path
import re
import subprocess
from order import HERE, assemble, disassemble, grade, graph, require, run, validate

VARIANTS={
    'stock':[],
    'without-pre':['-enable-misched=false'],
    'without-post':['-enable-post-misched=false'],
    'without-both':['-enable-misched=false','-enable-post-misched=false'],
    'without-pressure':['-misched-regpressure=false'],
    'topdown':['-misched-prera-direction=topdown'],
    'bottomup':['-misched-prera-direction=bottomup'],
    'postbottomup':['-misched-postra-direction=bottomup']}
STAGES=(('Before','machine-scheduler'),('After','machine-scheduler'),
        ('After','virtregrewriter'),('Before','postmisched'),('After','postmisched'))


def stage(log,when,key):
    headers=[s for s in log.splitlines() if s.startswith('# *** IR Dump '+when+' ') and '('+key+')' in s]
    require(len(headers)==1,'pass not found or ambiguous '+key)
    region=log.split(headers[0],1)[1].split('# End machine code for function',1)[0]
    code=[]
    for line in region.splitlines():
        if re.search(r' = (LDR|UDIV|SUB|MADD|ORR)',line):
            code.append(re.sub(r'^\d+B\s+','',line.strip()).split(' :: ')[0])
    require(len(code)==17,'different machine lowering')
    pointer,=[i for i,s in enumerate(code,1) if 'LDRXui' in s]
    divide,=[i for i,s in enumerate(code,1) if 'UDIVWr' in s]
    loads=[i for i,s in enumerate(code,1) if 'LDRWui' in s]
    require(len(loads)==5,'unexpected loads')
    # Identify the gain by its address producer even after physical allocation.
    dest=code[pointer-1].split(' = ')[0].split()[-1].split(':')[0]
    gain,=[i for i in loads if re.search(re.escape(dest)+r'[:,]',code[i-1].split('LDRWui')[1])]
    return dict(pointer=pointer,gain=gain,divide=divide,instructions=code)


def main(out):
    out.mkdir(exist_ok=False)
    target='cortex-a55'
    flags=['clang++','--target=aarch64-unknown-linux-gnu','-mcpu='+target,'-O3','-std=c++20',
           '-nostdinc++','-ffreestanding','-c',HERE/'kernel.cpp']
    choices={}
    for name,settings in VARIANTS.items():
        obj=out/(name+'.o')
        switches=[s for value in settings for s in ('-mllvm',value)]
        run([*flags,*switches,'-o',obj])
        code=disassemble(obj)
        choices[name]=dict(options=settings,assembly=[s.text for s in code],**grade(target,code))
    trace=out/'traced.o'
    p=subprocess.run([*flags,'-o',trace,'-mllvm','-filter-print-funcs=issue_score',
                      '-mllvm','-print-before-all','-mllvm','-print-after-all'],
                     check=True,text=True,capture_output=True,timeout=120)
    require(trace.read_bytes()==(out/'stock.o').read_bytes(),'dump changed the object')
    observations={a+' '+b:stage(p.stderr,a,b) for a,b in STAGES}
    base=disassemble(trace)
    uses,result=graph(base)
    record,=[r for r in json.loads((HERE/'data/orders.json').read_bytes())['records'] if r['target']==target]
    require([s.text for s in base]==record['variants']['stock']['assembly'],'release mismatch')
    from order import decode
    frozen=record['variants']['control']
    control=[decode(int(w,16),t) for w,t in zip(frozen['words'],frozen['assembly'])]
    trial=record['order']
    require(len(trial)==17 and trial[4]==14 and trial[8]==15,'different order')
    # A 2 x 2 intervention. Keep or move the load pair. Independently
    # keep or permute the other 15 operations. Never feed this into dispatch.
    cases={}
    for move in (False,True):
        for rest in (False,True):
            chosen=trial if rest else list(range(17))
            order=[v for v in chosen if v not in (14,15)]
            order.insert(4 if move else 14,14)
            order.insert(8 if move else 15,15)
            name=('early' if move else 'late')+'-'+('reordered' if rest else 'original')
            code=assemble([control[i] for i in order],out,name)
            validate(code,base,uses,result,order)
            cases[name]=dict(order=order,**grade(target,code))
    probes={}
    # The divide and pointer load use disjoint registers in the common
    # allocation. Reverse just these two instructions in an isolated block.
    for name,indices in [('divide-first',[13,14]),('load-first',[14,13])]:
        pair=[control[i] for i in indices]
        require(set(pair[0].regs).isdisjoint(pair[1].regs),'probe registers overlap')
        probes[name]=dict(assembly=[s.text for s in pair],**grade(target,pair))
    report=dict(clang=run(['clang++','--version']).splitlines()[0],stages=observations,
                variants=choices,interventions=cases,probes=probes)
    (out/'diagnosis.json').write_text(json.dumps(report,indent=2)+'\n')
    for name,entry in observations.items(): print(name,entry['pointer'],entry['gain'],entry['divide'])
    for name,entry in {**choices,**cases,**probes}.items(): print(name,entry['cycles'],entry['issue'])


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('out',type=Path)
    main(p.parse_args().out)
