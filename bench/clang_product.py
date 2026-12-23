#!/usr/bin/env python3
"""Use both compilers to build and run Priroda's known-answer study on macOS.

Use the same driver in link mode and the same absolute output paths for each
variant. Keep all products and logs in a private worker directory. Reject a
change in any object, final binary, output field other than solve_ns, exit
status or diagnostic. No performance claim follows from identical programs.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time


SOURCES=('src/encoder.cpp','src/program.cpp','src/image.cpp','src/flow.cpp',
         'src/dispatch.cpp','src/regions.cpp','src/hierarchy.cpp','src/expand.cpp','src/bounds.cpp',
         'bench/nested.cpp','bench/shuffle/cases.cpp','bench/shuffle/audit.cpp')


def key(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f,'sha256').digest()


def invoke(command,folder):
    p=subprocess.run(command,cwd=folder,timeout=360,capture_output=True)
    if p.returncode:
        raise RuntimeError(p.stderr.decode('utf8','replace')[:960])
    return p.stdout,p.stderr


def measure(binary,count):
    start=time.perf_counter_ns()
    output,err=invoke([binary,str(count)],binary.parent)
    wall=time.perf_counter_ns()-start
    rows=list(map(json.loads,output.splitlines()))
    if len(rows)!=2 or any(v['graphs']!=count for v in rows) or err:
        raise ValueError('unexpected workload size or diagnostics')
    clocks=[r.pop('solve_ns') for r in rows]
    return rows,dict(whole_run_ns=wall,solve_ns=clocks)


def build(compiler,a,directory):
    src=a.priroda.absolute()
    common=['-std=c++20','-O3','-DNDEBUG','-resource-dir',a.resources.absolute(),
            '-isysroot',a.sdk.absolute(),'-nostdinc++','-isystem',a.libcxx.absolute(),
            '-I',src/'include']
    results=[]
    paths=[]
    for i,f in enumerate(SOURCES):
        obj=directory/f'{i}.o'
        if obj.exists(): obj.unlink()
        diagnostics=invoke([compiler,*common,'-c',src/f,'-o',obj],directory)
        paths.append(obj)
        results.append((key(obj),obj.stat().st_size,diagnostics))
    product=directory/'study'
    if product.exists(): product.unlink()
    notes=invoke([a.linker.absolute(),'-O3','-isysroot',a.sdk.absolute(),
                  *paths,'-o',product],directory)
    results.append((key(product),product.stat().st_size,notes))
    return product,results


def run(a):
    directory=a.output.resolve()
    directory.mkdir(parents=True,exist_ok=False)
    count=10000
    tools={'stock':a.stock.absolute(),'trial':a.trial.absolute()}
    products={}
    reference=None
    answer=None
    for name,binary in tools.items():
        product,checks=build(binary,a,directory)
        if reference is None: reference=checks
        if checks!=reference:
            changed=[file for file,x,y in zip((*SOURCES,'program'),reference,checks) if x!=y]
            raise ValueError('product mismatch '+str(changed))
        destination=directory/(name+'-study')
        product.replace(destination)
        products[name]=destination
        case,_=measure(destination,count)
        if answer is None: answer=case
        if answer!=case: raise ValueError('generated program diverged')
        print(name,'checked',len(SOURCES),'objects, executable and returned counts',flush=True)
    runs=[]
    for i in range(6):
        order=('stock','trial') if i%2==0 else ('trial','stock')
        row={'first':order[0]}
        for name in order:
            case,row[name]=measure(products[name],count)
            if case!=answer: raise ValueError('generated program changed answer')
        runs.append(row)
    result=dict(identical_objects=len(SOURCES),object_bytes=sum(r[1] for r in reference[:-1]),
                executable_bytes=reference[-1][1],identical_executable=True,graphs_per_model=count,
                rounds=runs,answers=answer)
    (directory/'product.json').write_text(json.dumps(result,indent=2)+'\n')
    print('verified',len(runs),'pairs of byte-identical programs')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('stock','trial','output'): p.add_argument(k,type=Path)
    for k in ('linker','priroda','resources','sdk','libcxx'):
        p.add_argument('--'+k,type=Path,required=True)
    run(p.parse_args())
