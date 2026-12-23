#!/usr/bin/env python3
"""Reconcile modeled block-local wait and counted work for a Diagnostic or SourceManager profile.

Count each block once per visit. Bound calls have already contributed their
own rows, so strip child waits at every matched caller. Opaque operations stay
conditional. Compare the as-compiled orders in both images before rescheduling.
"""
import argparse
from collections import Counter
import json
from pathlib import Path


def measure(profile):
    peak={}
    totals=Counter()
    with (profile/'observed.jsonl').open('rb') as stream:
        for line in stream:
            row=json.loads(line)
            key=(row['unit'],row['body'])
            if key in peak: raise ValueError('duplicate block')
            peak[key]=row['wait_before']
            wait=row['wait_before']
            for _,child in row['bindings']:
                child_key=(row['unit'],child)
                if child_key not in peak: raise ValueError('unmeasured bound call')
                wait-=peak[child_key]
            n=row['hits']
            if not 0<=wait<=row['own_before']: raise ValueError('invalid wait ledger')
            totals['wait']+=wait*n
            totals['elapsed']+=row['own_before']*n
            totals['blocks']+=n
            totals['conditional']+=int(row['opaque']!=0)*n
            totals['ir_visits']+=n*len(row['ops'])
            for name in ('load','store','br','call'):
                totals[name]+=n*row['ops'].count(name)
    reference=json.loads((profile/'summary.json').read_bytes())['weighted']
    if totals['elapsed']!=reference['before'] or totals['blocks']!=reference['visits']:
        raise ValueError('block population mismatch')
    return totals


def run(a):
    result={}
    for d in a.folders:
        value=measure(d/'measured')
        result[d.name]=dict(value)
        print(d.name,dict(value))
    with a.output.open('x') as f:
        f.write(json.dumps(result,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('output',type=Path)
    p.add_argument('folders',nargs='+',type=Path)
    run(p.parse_args())
