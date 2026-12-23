#!/usr/bin/env python3
"""Extract a reviewable set of counters for Clang 23.1.7's included locations.

Input is one directory from diagnostic_profile.py --subject SourceManager,
after running recursive on its scan and counts. The site checks intentionally
fail on different source versions or a changed control-flow shape.
"""
import argparse
from collections import Counter
import json
from pathlib import Path


def read(path):
    with path.open('rb') as data:
        for line in data:
            yield json.loads(line)


def collect(d):
    counts=json.loads((d/'counts.json').read_bytes())
    total=Counter()
    for row in counts.values(): total.update(row)
    selected=[]
    for row in read(d/'measured'/'observed.jsonl'):
        symbol=row['symbol']
        if not ('lookupOrInsertIntoBucket' in symbol and 'DenseMapIN5clang6FileIDENSt3__14pair' in symbol):
            continue
        selected.append(row)
    entry,=[r for r in selected if r['block']==0]
    retries,=[r for r in selected if ['DenseMap.h',780,28] in r['locations'] and 'add' in r['ops']]
    if entry['function']!=retries['function'] or entry['hits']!=total['getDecomposedIncludedLoc']:
        raise ValueError('function coverage differs, re-examine the counter sites')
    jobs=list(counts)
    if len(jobs)!=len(entry['samples']) or len(jobs)>10:
        raise ValueError('expected one sample per selection job in ordinal order')
    for name,n,steps in zip(jobs,entry['samples'],retries['samples']):
        if n!=counts[name]['getDecomposedIncludedLoc']: raise ValueError('inconsistent sample')
        counts[name]['linear_steps']=steps
    return dict(total=dict(total),observed=counts,symbol=entry['symbol'],
                linear_steps=retries['hits'],steps_per_query=retries['hits']/entry['hits'],
                site=['DenseMap.h',780,28],unit_work=sum(r['local_work'] for r in selected))


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('profile',type=Path)
    p.add_argument('output',type=Path)
    a=p.parse_args()
    result=collect(a.profile)
    with a.output.open('x') as target:
        target.write(json.dumps(result,indent=2)+'\n')
    print(result['total']['getDecomposedIncludedLoc'],result['linear_steps'],result['steps_per_query'])
