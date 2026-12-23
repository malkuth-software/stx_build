#!/usr/bin/env python3
"""Check all linked words before execution, then summarize paired native calls."""
import argparse
from collections import Counter,defaultdict
import csv
import json
from pathlib import Path
import re
import statistics
import subprocess


def check(image,orders):
    tool=subprocess.run(['llvm-objdump','-d',image],text=True,capture_output=True,check=True,timeout=45)
    lines=tool.stdout.splitlines()
    names=set()
    for case in orders:
        for name,version in case['variants'].items():
            symbol='_'+case['label']+'_'+name
            pos,=[i for i,line in enumerate(lines) if line.endswith(' <'+symbol+'>:')]
            address=int(lines[pos].split()[0],16)
            if address%128 or address in names: raise ValueError('unexpected function alignment')
            names.add(address)
            for offset,word in enumerate([*version['words'],'d65f03c0']):
                raw=lines[pos+1+offset]
                found=re.match(r'^\s*([a-f0-9]+):\s+([a-f0-9]{8})\s+',raw)
                if not found or int(found[1],16)!=address+4*offset or found[2]!=word:
                    raise ValueError('changed instruction '+raw)
    if len(names)!=9: raise ValueError('expected nine functions')
    print('all nine linked functions match the frozen AArch64 words')


def compare(group,a,b):
    values=[100*(1-int(row[b+'_ns'])/int(row[a+'_ns'])) for row in group]
    q=statistics.quantiles(values,n=4,method='inclusive')
    return dict(median_pct=statistics.median(values),wins=sum(v>0 for v in values),
                q1=q[0],q3=q[2],minimum=min(values),maximum=max(values))


def report(path):
    groups=defaultdict(list)
    with path.open() as f:
        for row in csv.DictReader(f):
            groups[row['target'],row['inputs']].append(row)
    if set(groups)!={(k,n) for k in ('a53','a55','m4') for n in ('parallel','chain')}:
        raise ValueError('unexpected groups')
    results=[]
    for (label,mode),g in sorted(groups.items()):
        if sorted(int(r['round']) for r in g)!=list(range(36)):
            raise ValueError('incomplete repetitions')
        if Counter(int(r['sequence']) for r in g)!={i:6 for i in range(6)}:
            raise ValueError('unbalanced orders')
        if {int(r['calls']) for r in g}!={1048576} or len({r['value'] for r in g})!=1:
            raise ValueError('workload mismatch')
        results.append(dict(target=label,inputs=mode,rounds=len(g),calls_per_round=1048576,
            rename=compare(g,'stock','control'),order=compare(g,'control','scheduled'),
            overall=compare(g,'stock','scheduled')))
    for mode in ('parallel','chain'):
        if len({r['value'] for (_,m),g in groups.items() if mode==m for r in g})!=1:
            raise ValueError('different outputs across CPU models')
    return results


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('orders',type=Path)
    p.add_argument('--binary',type=Path)
    p.add_argument('--measurements',type=Path)
    a=p.parse_args()
    if a.binary: check(a.binary,json.loads(a.orders.read_bytes())['records'])
    if a.measurements: print(json.dumps(report(a.measurements),indent=2))
