"""Reconcile counters for the two compiler trees and build outputs."""
import json
import sys
import csv
import math
from pathlib import Path
from collections import Counter
from rounds import digest,require,write

def read(path):
    return json.loads(path.read_bytes())


def get(root,name):
    where=root/name
    tree=where/'tree'
    stop=read(where/'stop.json')
    require(stop['status']==0,'incomplete '+name)
    targets={}
    jobs={}
    counts=Counter()
    for line in (tree/'.ninja_log').read_text().splitlines()[1:]:
        start,end,_,entry,_=line.split('\t')
        p=Path(entry)
        if p.is_absolute(): p=p.relative_to(tree)
        key=str(p)
        require('..' not in p.parts,'bad path')
        if key in targets:continue
        out=tree/p
        require(out.exists(),'missing output '+key)
        targets[key]=digest(out) if not out.is_symlink() else 'symlink:'+str(out.readlink())
        if out.suffix not in ('.o','.pch'):continue
        logfile=Path(str(out)+'.counter')
        require(logfile.is_file(),'missing selector '+key)
        pid,retired,cycles,user,system,child,kchild,runnable=map(int,logfile.read_text().split())
        require(retired>0 and cycles>0,'zero')
        stats=dict(retired=retired,cycles=cycles,child_ticks=child+kchild)
        jobs[key]=dict(pid=pid,job_ms=int(end)-int(start),**stats)
        kind='object' if out.suffix=='.o' else 'pch'
        counts[kind+'_jobs']+=1
        counts[kind+'_retired']+=retired
        counts[kind+'_cycles']+=cycles
        counts.update(stats)
    require(counts['object_jobs']==2881 and counts['pch_jobs']==5,'counter completeness')
    counts['ipc']=counts['retired']/counts['cycles']
    return dict(**read(where/'metadata.json'),**stop,**counts),targets,jobs


def main(root):
    data={}
    targets={}
    jobs={}
    for key in ('v1','v2'):
        data[key],targets[key],jobs[key]=get(root,key)
    x,y=data['v1'],data['v2']
    require(x['command_digest']==y['command_digest'],'flag mismatch')
    require(targets['v1'].keys()==targets['v2'].keys() and jobs['v1'].keys()==jobs['v2'].keys(),'jobs differ')
    changed=[p for p in targets['v1'] if targets['v1'][p]!=targets['v2'][p]]
    principal={p:dict(v1=targets['v1']['bin/'+p],v2=targets['v2']['bin/'+p]) for p in ('clang-23','llc','lld')}
    delta={k:dict(total=y[k]-x[k],pct=100*(y[k]/x[k]-1)) for k in
           ('retired','cycles','object_retired','object_cycles','elapsed_ns','ipc')}
    info=read(root/'started.json')
    report=dict(start_utc=info['utc'],launch_offset_ns=info['offset_ns'],jobs_each=info['jobs_each'],
                targets=info['targets'],builds=data,delta=delta,outputs=len(targets['v1']),
                changed=len(changed),changed_objects=sum(p.endswith('.o') for p in changed),principal=principal)
    write(root/'counts.json',report)
    write(root/'changed.json',changed)
    write(root/'processes.json',jobs)
    with (root/'measurements.csv').open('w') as f:
        output=csv.writer(f)
        output.writerow(['object','v1_retired','v2_retired','v1_cycles','v2_cycles','v1_ms','v2_ms'])
        for file in sorted(jobs['v1']):
            output.writerow([file]+[jobs[k][file][field] for field in ('retired','cycles','job_ms') for k in jobs])
    print(report)


if __name__=='__main__':
    main(Path(sys.argv[1]).resolve())
