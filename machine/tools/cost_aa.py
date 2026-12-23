"""Alternating stock x86 codegen pairs. The only variable is LLVM's own AA switch."""
import argparse
from pathlib import Path
import json
import re
from statistics import median
import subprocess
import time
from collect import sources,check
from corpus import cg,digest,env


def measure(a):
    a.out.mkdir(parents=True,exist_ok=False)
    binary=a.out/'result.o'
    modes=('default','use_aa')
    jobs=[j for j in sources(a.corpus) if j['arch']=='x86_64' and
          j['source'] in ('Serialization/ASTWriter.cpp','Sema/SemaLookup.cpp')]
    check(len(jobs)==2,'incorrect sample')
    baseline=json.loads((a.capture/'setup.json').read_bytes())
    check(digest(a.stock)==baseline['stock'],'compiler changed')
    expected={}
    report={}
    for j in jobs:
        unit=j['source']
        report[unit]=[]
        for mode in modes:
            extra=[] if mode=='default' else ['-mllvm','-enable-aa-sched-mi=true']
            cmd=[*cg(a.stock,j,a.corpus,binary),*extra]
            subprocess.run(cmd,env=env('off',j['arch']),check=True,timeout=300)
            expected[unit,mode]=digest(binary)
    for k in range(a.pairs):
        for n,j in enumerate(jobs):
            unit=j['source']
            record={}
            for mode in (modes if (k+n)%2==0 else modes[::-1]):
                cmd=cg(a.stock,j,a.corpus,binary,verify=False)
                if mode=='use_aa': cmd+=['-mllvm','-enable-aa-sched-mi=true']
                start=time.perf_counter_ns()
                p=subprocess.run(['/usr/bin/time','-lp',*cmd],env=env('off',j['arch']),
                                 capture_output=True,timeout=300,check=True)
                elapsed=time.perf_counter_ns()-start
                metrics=dict(elapsed_ns=elapsed)
                for key,label in (('retired','instructions retired'),('cycles','cycles elapsed')):
                    count,=re.findall(r'^\s*(\d+)\s+'+label+r'$',p.stderr.decode(),re.M)
                    metrics[key]=int(count)
                check(digest(binary)==expected[unit,mode],'object diverged')
                record[mode]=metrics
            report[unit].append(record)
        print('pair',k+1,flush=True)
    combined={}
    for key in ('retired','cycles','elapsed_ns'):
        pairs=[]
        for k in range(a.pairs):
            both=[sum(v[k][mode][key] for v in report.values()) for mode in modes]
            pairs.append(100*(both[1]/both[0]-1))
        combined[key]=dict(median_pct=round(median(pairs),4),min_pct=round(min(pairs),4),
                           max_pct=round(max(pairs),4))
    data=dict(observations=report,combined=combined)
    (a.out/'cost-aa.json').write_text(json.dumps(data,indent=2)+'\n')
    print(combined)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('stock','corpus','capture','out'):
        p.add_argument(key,type=Path)
    p.add_argument('--pairs',type=int,choices=(4,6,8,10),default=6)
    measure(p.parse_args())
