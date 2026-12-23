#!/usr/bin/env python3
"""Recompute aggregate timing claims and the slower cases from the public pairs."""
import argparse
from collections import Counter,defaultdict
import json
from pathlib import Path
import statistics

from compiler_pairs import summary


def review(folder,label):
    data=json.loads((folder/(label+'-summary.json')).read_bytes())
    rows=list(map(json.loads,(folder/(label+'-pairs.jsonl')).read_bytes().splitlines()))
    n=data['rounds']
    m=data['commands']
    if not data['identical'] or len(rows)!=data['measured_pairs'] or len(rows)!=n*m:
        raise ValueError('incomplete pairs')
    by_job=defaultdict(list)
    for row in rows:
        if row['stock']['bytes']!=row['trial']['bytes']:
            raise ValueError('different output lengths')
        by_job[row['name']].append(row)
    if len(by_job)!=m or summary(rows)!=data['by_group']:
        raise ValueError('summary mismatch')
    work={}
    for name,cases in by_job.items():
        if sorted(c['round'] for c in cases)!=list(range(n)): raise ValueError(name+' incomplete')
        if Counter(c['first'] for c in cases)!={'stock':n//2,'trial':n//2}:
            raise ValueError(name+' ordering imbalance')
        work[name]={}
        for field in ('wall_ns','instructions','cycles','peak_bytes'):
            work[name][field]=statistics.median(100*(1-c['trial'][field]/c['stock'][field]) for c in cases)
    out=dict(rounds=n,pairs=len(rows),commands=m,overall={},jobs=work)
    for field,col in data['by_group']['all'].items():
        changes=col['paired_reductions_pct']
        out['overall'][field]=dict(median=col['median_reduction_pct'],improved=col['improved'],
            best=max(changes),worst=min(changes),faster_cases=sum(r[field]>0 for r in work.values()))
    for v in ('stock','trial'):
        out[v+'_maximum_bytes']=max(row[v]['peak_bytes'] for row in rows)
    return out


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('labels',nargs='+')
    p.add_argument('--folder',type=Path,default=Path(__file__).resolve().parents[1]/'evidence/recursive')
    opts=p.parse_args()
    print(json.dumps({name:review(opts.folder,name) for name in opts.labels},indent=2))
