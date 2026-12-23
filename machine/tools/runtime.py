"""Measure the generated Clang programs. The scheduling probe does not run here.

Use a matched private Arm64 pair, a shared output pathname and identical
input commands. Validate successful artifacts and a failing diagnostic.
"""
import argparse
from collections import defaultdict
import json
import os
from pathlib import Path
import re
from statistics import median
import subprocess
import time

from collect import check
from corpus import digest,flags

CASES=(
    ('syntax','Sema/SemaExpr.cpp'),
    ('header','AST/ASTContext.cpp'),
    ('bitcode','Parse/ParseExpr.cpp'),
    ('object','Lex/PPExpressions.cpp'),
)
MODES=('stock','selected')
FIELDS=('retired','cycles','elapsed_ns')


def inputs(build,out):
    db=json.loads((build/'compile_commands.json').read_bytes())
    values=[]
    for kind,unit in CASES:
        row,=[r for r in db if r['file'].endswith('/clang/lib/'+unit)]
        words=flags(row,'arm64')
        check(words[-3:]==['-gline-tables-only','-c','-emit-llvm'],'unexpected options')
        words=words[:-3]
        check(words.count(row['file'])==1,'unexpected source input')
        words.remove(row['file'])
        source=Path(row['file'])
        dest=None
        label=unit
        if kind=='syntax': words+=['-fsyntax-only']
        if kind=='header':
            label='clang/AST/ASTContext.h'
            source=source.parents[2]/'include'/label
            check(source.is_file(),'missing Clang header')
            words+=['-x','c++-header','-c','-Xclang','-fno-pch-timestamp']
            dest=out/'output.pch'
        if kind=='bitcode':
            words+=['-c','-emit-llvm']
            dest=out/'output.bc'
        if kind=='object':
            words+=['-c']
            dest=out/'output.o'
        if dest: words+=['-o',dest]
        words.append(source)
        values.append((kind,label,words,dest))
    return values


def read_timer(log,metrics):
    lines=log.decode('utf8')
    check('warning:' not in lines and 'error:' not in lines and 'PRIRODA ' not in lines,'compiler diagnostic')
    for key,label in [('retired','instructions retired'),('cycles','cycles elapsed')]:
        count,=re.findall(r'^\s*(\d+)\s+'+label+r'$',lines,re.M)
        check(int(count)>0,'counter unavailable')
        metrics[key]=int(count)


def summarize(rows):
    summary={}
    for k in FIELDS:
        ratios=[100*(pair['selected'][k]/pair['stock'][k]-1) for pair in rows]
        summary[k]=dict(median_pct=round(median(ratios),5),min_pct=round(min(ratios),5),
                        max_pct=round(max(ratios),5),lower=sum(x<0 for x in ratios))
    return summary


def run(a):
    build=a.build.resolve(strict=True)
    out=a.output.resolve()
    out.mkdir(parents=True,exist_ok=False)
    pair=a.pair.resolve(strict=True)
    manifest=json.loads((pair/'identity.json').read_bytes())
    tools={k:pair/k/'clang-23' for k in MODES}
    tools['original']=build/'bin/clang-23'
    for k,t in tools.items():
        check(digest(t)==(manifest['stock'] if k=='original' else manifest['tools'][k]),'compiler changed')
    env=dict(os.environ,LC_ALL='C',STX_MACHINE='off',STX_REGIONS='')
    base=['-resource-dir',build/'lib/clang/23','-fno-color-diagnostics']
    diagnostics=[]
    for name,tool in tools.items():
        error=subprocess.run([tool,*base,'-std=c++20','-fsyntax-only','-x','c++','-'],
                              input=b'int main(){ return missing_name; }\n',cwd=build,env=env,capture_output=True)
        check(error.returncode==1 and b'undeclared identifier' in error.stderr,'unexpected failing diagnostic')
        diagnostics.append(error.stderr)
    check(len(set(diagnostics))==1,'diagnostic changed')
    cases=inputs(build,out)
    expected={}
    sizes={}
    for kind,label,words,dest in cases:
        p=subprocess.run([tools['original'],*base,*words],cwd=build,env=env,timeout=450,capture_output=True)
        check(p.returncode==0 and not p.stderr and not p.stdout,p.stderr[-1000:])
        expected[kind]=digest(dest) if dest else None
        sizes[kind]=dest.stat().st_size if dest else None
    history=defaultdict(list)
    combined=[]
    for k in range(-1,a.pairs):
        rows={mode:{field:0 for field in FIELDS} for mode in MODES}
        for j,(kind,label,words,dest) in enumerate(cases):
            sample={}
            for mode in (MODES if (k+j)%2==0 else MODES[::-1]):
                command=['/usr/bin/time','-lp',tools[mode],*base,*words]
                start=time.perf_counter_ns()
                p=subprocess.run(command,cwd=build,env=env,capture_output=True,timeout=450)
                elapsed=time.perf_counter_ns()-start
                check(p.returncode==0 and not p.stdout,'compiler failed on '+kind)
                metrics=dict(elapsed_ns=elapsed)
                read_timer(p.stderr,metrics)
                if dest:
                    check(digest(dest)==expected[kind],kind+' differs from original compiler')
                sample[mode]=metrics
                for field in FIELDS: rows[mode][field]+=metrics[field]
            if k>=0: history[kind].append(sample)
        print('completed round',k,flush=True)
        if k>=0:
            combined.append(rows)
            (out/'progress.json').write_text(json.dumps(history))
    report=dict(architecture='arm64',units=manifest['units'],changed_objects=manifest['changed'],
                paired_rounds=a.pairs,warmup_pairs=1,diagnostics_equal=True,artifacts_equal=True,
                artifact_bytes=sizes,inputs={kind:label for kind,label,_,_ in cases},
                summary={kind:summarize(data) for kind,data in history.items()},
                combined=summarize(combined),observations=history)
    (out/'runtime.json').write_text(json.dumps(report,indent=2)+'\n')
    print(report['combined'])


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for name in ('build','pair','output'):
        p.add_argument(name,type=Path)
    p.add_argument('--pairs',type=int,choices=(4,6,8,10,12),default=8)
    run(p.parse_args())
