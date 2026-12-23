#!/usr/bin/env python3
"""Observe actual Diagnostic.cpp or SourceManager.cpp visits in a separate, untimed build."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
from clang_blocks import link_args
from compiler_pairs import command
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from recursive import read_counts


def run(a):
    build=a.build.resolve()
    out=a.output.resolve()
    out.mkdir(exist_ok=False)
    scan=out/'scan'
    data=out/'counts'
    scan.mkdir()
    data.mkdir()
    flags=json.loads((build/'compile_commands.json').read_bytes())
    name=a.subject+'.cpp'
    entry,=[v for v in flags if v['file'].endswith('/lib/Basic/'+name)
            and v['output'].endswith('obj.clangBasic.dir/'+name+'.o')]
    args=shlex.split(entry['command'])
    if a.overlay:
        if args.count('-ivfsoverlay')!=1: raise ValueError('expected compatible overlay')
        after=a.overlay.resolve()
        original=Path(args[args.index('-ivfsoverlay')+1])
        from clang_variant import mapping
        x,y=mapping(original),mapping(after)
        if not x.keys()<=y.keys() or any(x[n].read_bytes()!=y[n].read_bytes()
                for n in x if not n.endswith('/lib/Basic/'+name) and not (
                    a.archive and n.endswith('/lib/Basic/Diagnostic.cpp'))):
            raise ValueError('headers or other implementations differ')
        if set(y)-set(x)-{entry['file']}: raise ValueError('unexpected overlay changes')
        args[args.index('-ivfsoverlay')+1]=str(after)
    args[args.index('-o')+1]=str(scan/'00001.bc')
    args+=['-gline-tables-only','-emit-llvm']
    subprocess.run(args,cwd=build,check=True)
    with (scan/'00001.jsonl').open('x') as facts:
        subprocess.run(['stx-extract',scan/'00001.bc'],stdout=facts,check=True)
    (scan/'index.ndjson').write_text(json.dumps(dict(facts='00001.jsonl',file=entry['file']))+'\n')
    subprocess.run(['stx-count','1',scan/'00001.bc',out/'counters.bc'],check=True)
    subprocess.run(['opt','-passes=instrprof','-instrprof-atomic-counter-update-all',out/'counters.bc',
                    '-o',out/'diagnostic.bc'],check=True)
    obj=out/(name+'.o')
    subprocess.run(['llc','-O1','-filetype=obj',out/'diagnostic.bc','-o',obj],check=True)
    archive=out/'libclangBasic.a'
    shutil.copyfile(a.archive or build/'lib'/archive.name,archive)
    subprocess.run(['llvm-ar','rcs',archive,obj],check=True)
    if subprocess.check_output(['llvm-ar','t',archive])!=subprocess.check_output(['llvm-ar','t',build/'lib'/archive.name]):
        raise ValueError('archive mismatch')
    link=out/'link.txt'
    commands=subprocess.check_output(['ninja','-C',build,'-t','commands','bin/clang-23'],text=True)
    link.write_text(commands.strip().splitlines()[-1]+'\n')
    line=link_args(build,link)
    line[0]=shutil.which('clang++')
    line[line.index('lib/libclangBasic.a')]=str(archive)
    binary=out/'clang-23'
    line[line.index('-o')+1]=str(binary)
    with (out/'link.log').open('w') as stream:
        subprocess.run([*line,'-fprofile-instr-generate'],check=True,cwd=build,stderr=stream)
    symbols=[json.loads(x)['function'] for x in (scan/'00001.jsonl').read_bytes().splitlines()]
    result={}
    for i,job in enumerate(json.loads(a.workload.read_bytes())):
        with tempfile.TemporaryDirectory(dir=out) as tmp:
            d=Path(tmp)
            env=dict(os.environ,LLVM_PROFILE_FILE=str(d/'run-%p.profraw'))
            subprocess.run(command(job,binary,d/'artifact'),cwd=job['cwd'],env=env,
                           capture_output=True,timeout=480,check=True)
            path=data/f'{i}.txt'
            subprocess.run(['llvm-profdata','merge','-sparse','--text',*d.glob('*.profraw'),'-o',path],check=True)
            items=Counter()
            with path.open() as stream:
                for unit,fn,hits in read_counts(stream):
                    name=symbols[fn]
                    owner='DiagStateMap' if a.subject=='Diagnostic' else 'SourceManager'
                    methods=('lookup','getFile','append') if a.subject=='Diagnostic' else (
                        'getDecomposedIncludedLoc','isInTheSameTranslationUnit',
                        'isBeforeInTranslationUnit','getInBeforeInTUCache','getFileIDSlow')
                    for method in methods:
                        if f'{owner}{len(method)}{method}E' in name:
                            items[method]+=hits[0]
                            items[method+'_blocks']+=sum(hits)
            result[job['name']]=dict(items)
            print(job['name'],result[job['name']],flush=True)
    (out/'counts.json').write_text(json.dumps(result,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for x in ('build','workload','output'): p.add_argument(x,type=Path)
    p.add_argument('--overlay',type=Path)
    p.add_argument('--archive',type=Path,help='matching Basic archive for the selected overlay')
    p.add_argument('--subject',choices=('Diagnostic','SourceManager'),default='Diagnostic')
    run(p.parse_args())
