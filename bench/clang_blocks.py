#!/usr/bin/env python3
"""Build an isolated, count-only Clang from a trusted optimized-bitcode scan.

The compilation database, static archives and link line must describe the same
Clang build. Only source object members present in the scan are replaced. No
file in the input build is patched. Use a separate output directory.
"""
import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import time


def unit(record):
    target=re.search(r'CMakeFiles/(?:obj\.)?([^.]+)\.dir/',record['output'])
    if not target:
        raise ValueError('unrecognized CMake output')
    return target[1],Path(record['output']).name


def load(database,index):
    db=json.loads(database.read_bytes())
    selected={}
    with (index/'index.ndjson').open() as stream:
        for line in stream:
            entry=json.loads(line)
            stem=Path(entry['facts']).stem
            i=int(stem)
            if db[i]['file']!=entry['file'] or i in selected:
                raise ValueError('mismatched or duplicate unit')
            selected[i]=index/(stem+'.bc')
    return db,selected


def link_args(origin,link):
    words=shlex.split(link.read_text())
    if words[:2]==[':','&&'] and words[-2:]==['&&',':']:
        words=words[2:-2]
    if words.count('-o')!=1 or any(w in ('&&','||',';','|') for w in words):
        raise ValueError('supply one reviewed linker invocation')
    cache=(origin/'CMakeCache.txt').read_text()
    old=re.search(r'^CMAKE_CACHEFILE_DIR:INTERNAL=(.*)$',cache,re.M)
    if old: words=[w.replace(old[1]+'/',str(origin)+'/') for w in words]
    return words


def build(args):
    start=time.monotonic()
    db,selected=load(args.database,args.scan)
    out=args.output.resolve()
    origin=args.build.resolve()
    out.mkdir(parents=True,exist_ok=args.resume)
    if out==origin: raise ValueError('profiling directory must be separate')
    key=[(i,p.name,p.stat().st_size,p.stat().st_mtime_ns) for i,p in sorted(selected.items())]
    manifest=json.dumps(dict(index=key,tool=args.counter.resolve().stat().st_mtime_ns,
                             compiler=subprocess.check_output(['llc','--version'],text=True).splitlines()[0]))
    identity=out/'inputs.json'
    if identity.exists():
        if identity.read_text()!=manifest: raise ValueError('start in a fresh output directory')
    else:
        identity.write_text(manifest)
    words=link_args(origin,args.link)
    groups=defaultdict(list)
    drivers={}
    objects={}
    for i in sorted(selected):
        target,name=unit(db[i])
        path=out/str(i)/name
        objects[i]=path
        if target=='clang':
            driver=Path(db[i]['output'])
            if driver.is_absolute(): driver=driver.relative_to(origin)
            drivers[str(driver)]=str(path)
        else:
            groups['lib/lib'+target+'.a'].append(path)
    for lib,items in groups.items():
        actual=subprocess.check_output(['llvm-ar','t',origin/lib],text=True).splitlines()
        if actual!=[p.name for p in items] or lib not in words: raise ValueError('archive mismatch '+lib)
    if not set(drivers)<=set(words): raise ValueError('unknown driver member')

    def compile_unit(i):
        dest=objects[i]
        dest.parent.mkdir(exist_ok=True)
        if args.resume and dest.is_file(): return
        if shutil.disk_usage(out).free<2<<30: raise OSError('insufficient scratch space')
        with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
            d=Path(tmp)
            with (dest.parent/'instrument.log').open('w') as log:
                subprocess.run([args.counter,str(i),selected[i],d/'probed.bc'],check=True,
                               stdout=log,stderr=log,timeout=300)
                subprocess.run(['opt','-passes=instrprof','-instrprof-atomic-counter-update-all',
                                d/'probed.bc','-o',d/'counted.bc'],check=True,stderr=log,timeout=300)
                subprocess.run(['llc','-O1','-filetype=obj',d/'counted.bc','-o',d/'new.o'],
                               check=True,stderr=log,timeout=600)
            (d/'new.o').replace(dest)

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for num,_ in enumerate(pool.map(compile_unit,sorted(selected)),1):
            if num%25==0 or num==len(objects): print(num,'objects',round(time.monotonic()-start,1),flush=True)
    for lib,items in groups.items():
        dest=out/Path(lib).name
        with tempfile.TemporaryDirectory(dir=out) as tmp:
            archive=Path(tmp)/dest.name
            subprocess.run(['llvm-ar','qc',archive,*items],check=True)
            subprocess.run(['llvm-ranlib',archive],check=True)
            archive.replace(dest)
        words=[str(dest) if x==lib else x for x in words]
    words=[drivers.get(x,x) for x in words]
    words[0]=shutil.which('clang++')
    words[words.index('-o')+1]=str(out/'clang-23')
    with (out/'link.log').open('w') as log:
        subprocess.run([*words,'-fprofile-instr-generate'],cwd=origin,stderr=log,check=True,timeout=360)
    print('built',len(groups),'archives',len(drivers),'driver objects',round(time.monotonic()-start,1),flush=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ('database','scan','build','link','output'):
        parser.add_argument(name,type=Path)
    parser.add_argument('--counter',type=Path,required=True)
    parser.add_argument('--jobs',type=int,choices=range(1,5),default=1)
    parser.add_argument('--resume',action='store_true')
    build(parser.parse_args())
