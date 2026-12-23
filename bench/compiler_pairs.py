#!/usr/bin/env python3
"""Pair two trusted Clang binaries using identical reviewed commands, cwd and output names.

Pass a JSON list of {name, group, cwd, flags}. Flags start after the
executable. Use the literal @OUTPUT@ as the sole destination for output
jobs. Syntax-only jobs write no file. Only aggregate fields are emitted.
"""
import argparse
from collections import defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time


def command(record,compiler,target):
    args=record['flags']
    if args.count('@OUTPUT@')>1 or ('-o' in args and args[args.index('-o')+1]!='@OUTPUT@'):
        raise ValueError('provide a single output placeholder')
    if '-o' not in args and '-fsyntax-only' not in args:
        raise ValueError('expected a diagnostic-only command or explicit output')
    return [str(compiler)]+[str(target) if x=='@OUTPUT@' else x for x in args]


def digest(file):
    if not file.is_file(): return None
    with file.open('rb') as data:
        return hashlib.file_digest(data,'sha256').hexdigest()


def invoke(record,compiler,folder,measure):
    target=folder/'artifact'
    if target.exists(): target.unlink()
    cmd=command(record,compiler,target)
    if measure and sys.platform=='darwin':
        cmd=['/usr/bin/time','-lp',*cmd]
    start=time.perf_counter_ns()
    p=subprocess.run(cmd,capture_output=True,cwd=record['cwd'],timeout=360)
    ns=time.perf_counter_ns()-start
    if p.returncode:
        raise RuntimeError(record['name']+' failed\n'+p.stderr[:900].decode(errors='replace'))
    err=p.stderr
    stats={}
    if measure and sys.platform=='darwin':
        match=re.search(rb'(?m)^real\s+[0-9.]+\s*$',err)
        if not match: raise RuntimeError('unknown time -lp format')
        counters=err[match.start():]
        err=err[:match.start()]
        for label,key in [('instructions retired','instructions'),('cycles elapsed','cycles'),
                          ('peak memory footprint','peak_bytes')]:
            m=re.search(rb'(?m)^\s*(\d+)\s+'+label.encode()+rb'\s*$',counters)
            if not m: raise RuntimeError('unavailable counter '+label)
            stats[key]=int(m[1])
    if ('@OUTPUT@' in record['flags'])!=target.is_file():
        raise ValueError('unexpected output status')
    check=(digest(target),hashlib.sha256(p.stdout).hexdigest(),hashlib.sha256(err).hexdigest())
    size=target.stat().st_size if target.exists() else 0
    return dict(wall_ns=ns,bytes=size,**stats),check


def summary(rows):
    fields=[k for k in ('wall_ns','instructions','cycles') if k in rows[0]['stock']]
    sections=sorted({v['group'] for v in rows})
    result={}
    for group in [*sections,'all']:
        subset=[a for a in rows if group=='all' or a['group']==group]
        table={}
        for what in fields:
            sums=defaultdict(lambda:[0,0])
            for v in subset:
                pair=sums[v['round']]
                pair[0]+=v['stock'][what]
                pair[1]+=v['trial'][what]
            ratios=[b/a for a,b in sums.values()]
            mids=statistics.median(ratios)
            table[what]=dict(stock_median=statistics.median(a for a,b in sums.values()),
                             trial_median=statistics.median(b for a,b in sums.values()),
                             median_reduction_pct=100*(1-mids),improved=sum(v<1 for v in ratios),
                             paired_reductions_pct=[100*(1-v) for v in ratios])
        result[group]=table
    return result


def run(a):
    manifest=json.loads(a.manifest.read_bytes())
    if not 1<=len(manifest)<=2048 or not 1<=a.rounds<=256:
        raise ValueError('study extent')
    if len({row['name'] for row in manifest})!=len(manifest):
        raise ValueError('duplicate case')
    dest=a.output.resolve()
    dest.mkdir(parents=True,exist_ok=False)
    tools={'stock':a.stock.absolute(),'trial':a.trial.absolute()}
    for path in tools.values():
        if not path.is_file(): raise ValueError('missing compiler')
    rows=[]
    ref={}
    with tempfile.TemporaryDirectory(dir=dest) as temporary:
        folder=Path(temporary)
        for entry in manifest:
            index=entry['name']
            for label,tool in tools.items():
                _,artifact=invoke(entry,tool,folder,False)
                if label=='stock': ref[index]=artifact
                if artifact!=ref[index]:
                    raise RuntimeError('warm-up mismatch '+index+' '+str(artifact)+' vs '+str(ref[index]))
            print('checked',index,flush=True)
        with (dest/'pairs.jsonl').open('x') as log:
            for r in range(a.rounds):
                for k in range(len(manifest)):
                    item=manifest[(k+r)%len(manifest)]
                    index=item['name']
                    seq=['stock','trial']
                    if (r+manifest.index(item))%2:seq.reverse()
                    data=dict(name=index,group=item['group'],round=r,first=seq[0])
                    for label in seq:
                        data[label],check=invoke(item,tools[label],folder,True)
                        if check!=ref[index]:
                            raise RuntimeError('timed mismatch '+index+' '+label+' '+str(check)+' vs '+str(ref[index]))
                    log.write(json.dumps(data,separators=(',',':'))+'\n')
                    log.flush()
                    rows.append(data)
                print('round',r+1,'of',a.rounds,flush=True)
    report=dict(commands=len(manifest),rounds=a.rounds,measured_pairs=len(rows),
                identical=True,by_group=summary(rows))
    (dest/'summary.json').write_text(json.dumps(report,indent=2)+'\n')
    for group,table in report['by_group'].items():
        print(group,{k:round(v['median_reduction_pct'],4) for k,v in table.items()})


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for f in ('stock','trial','manifest','output'):p.add_argument(f,type=Path)
    p.add_argument('--rounds',type=int,default=8)
    run(p.parse_args())
