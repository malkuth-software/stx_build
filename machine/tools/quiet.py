"""Measure compiler work in quiet modes. No per-region clocks, logs or verifier."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
from statistics import median
import subprocess
import time
from corpus import ARCHES, cg, env, digest
from collect import sources,check

MODES=('stock','off','masks','dry','apply')
METRICS=('retired','cycles','elapsed_ns')


def replay(a,job,mode,out,baseline,selected):
    tool=a.stock if mode=='stock' else a.probe
    cmd=cg(tool,job,a.corpus,out,verify=False)
    e=env(mode,job['arch'])
    if mode=='selected':
        e["STX_REGIONS"]=selected['mask']
    start=time.perf_counter_ns()
    result=subprocess.run(['/usr/bin/time','-lp',*cmd],capture_output=True,env=e,timeout=300)
    elapsed=time.perf_counter_ns()-start
    check(result.returncode==0,'compilation failed')
    lines=result.stderr.decode('utf8')
    check('PRIRODA ' not in lines and 'warning:' not in lines and not result.stdout,'unexpected compiler output')
    counts=dict(elapsed_ns=elapsed)
    for key,label in (('retired','instructions retired'),('cycles','cycles elapsed')):
        m=re.findall(r'^\s*(\d+)\s+'+label+r'$',lines,re.M)
        check(len(m)==1 and int(m[0])>0,'missing hardware count')
        counts[key]=int(m[0])
    actual=digest(out)
    expected=baseline['trial' if mode in ('apply','defer','memo') else 'stock']['object_sha']
    if mode=='selected': expected=selected['selected']['object_sha']
    check(actual==expected,'output differs from verified binary')
    return counts


def summarize(records,selected,modes):
    groups=defaultdict(dict)
    for r in records:
        if selected!='all' and r['arch']!=selected: continue
        groups[r['round'],r['unit'],r['arch']][r['mode']]=r
    totals=defaultdict(lambda:defaultdict(lambda:defaultdict(int)))
    for (k,source,arch),g in groups.items():
        check(sorted(g)==sorted(modes),'missing mode')
        for mode,r in g.items():
            for key in METRICS: totals[k][mode][key]+=r[key]
    rows={}
    pairs=[('off','stock'),('apply','off'),('apply','stock')]
    if 'selected' in modes:
        pairs.extend([('selected','off'),('defer','off'),('defer','apply'),('selected','apply'),
                      ('memo','off'),('memo','defer'),('memo','apply'),('selected','stock')])
    else:
        pairs.extend([('masks','off'),('dry','off'),('dry','masks')])
    for mode,base in pairs:
        changes={}
        for key in METRICS:
            ratios=[100*(g[mode][key]/g[base][key]-1) for g in totals.values()]
            changes[key]=dict(median_pct=round(median(ratios),4),
                              min_pct=round(min(ratios),4),max_pct=round(max(ratios),4))
        rows[mode+'_over_'+base]=changes
    return dict(rounds=list(totals.values()),comparisons=rows)


def measure(a):
    jobs=sources(a.corpus)[:8*len(ARCHES)]
    setup=json.loads((a.reference/'setup.json').read_bytes())
    modes=MODES
    if a.selection:
        identity=json.loads((a.selection/'setup.json').read_bytes())
        check(identity==dict(probe=digest(a.probe),reference=setup),'wrong replay')
        check(setup['stock']==digest(a.stock),'wrong baseline')
        modes=('stock','off','apply','defer','memo','selected')
    else: check(setup==dict(stock=digest(a.stock),probe=digest(a.probe)),'changed compiler')
    check(a.rounds%len(modes)==0,'rotate each position equally')
    a.out.mkdir(parents=True,exist_ok=False)
    records=[]
    for k in range(-1,a.rounds):
        sequence=list(enumerate(jobs))
        if k%2: sequence.reverse()
        for j,job in sequence:
            ref=json.loads((a.reference/(job['file'][:-3]+'.json')).read_bytes())
            check(ref['input']==job,'input changed')
            selected=None
            if a.selection:
                selected=json.loads((a.selection/(job['file'][:-3]+'.json')).read_bytes())
                check(selected['input']==job,'mismatched selection')
            offset=(k+j)%len(modes)
            order=modes[offset:]+modes[:offset]
            if (k//len(modes))%2: order=order[::-1]
            for mode in order:
                counts=replay(a,job,mode,a.out/'bench.o',ref,selected)
                if k>=0:
                    records.append(dict(unit=job['source'],arch=job['arch'],round=k,mode=mode,**counts))
        print('completed round',k,flush=True)
        (a.out/'private.json').write_text(json.dumps(records))
    report=dict(rounds=a.rounds,units=[j['source'] for j in jobs if j['arch']==ARCHES[0]],
                modes=modes,warmups=1,outputs_verified=len(records),
                summaries={key:summarize(records,key,modes) for key in (*ARCHES,'all')})
    (a.out/'quiet.json').write_text(json.dumps(report,indent=2)+'\n')
    print(report['summaries']['all']['comparisons'])


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('stock','probe','corpus','reference','out'):
        p.add_argument(key,type=Path)
    p.add_argument('--rounds',type=int,choices=(5,6,10,12),default=5)
    p.add_argument('--selection',type=Path)
    measure(p.parse_args())
