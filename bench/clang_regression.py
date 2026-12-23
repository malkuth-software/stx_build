#!/usr/bin/env python3
"""Compare two Clang lit reports by test name, keeping only statuses and counts.

An optional control retry repairs only a tool missing at first execution.
A retried test that actually ran and failed stays a failure.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re


def load(path):
    results=json.loads(path.read_bytes())['tests']
    named={t['name']:t for t in results}
    if not results or len(named)!=len(results): raise ValueError('empty or duplicate lit entries')
    return named


def counts(items):
    return dict(Counter(t['code'] for t in items.values()))


def basic(path):
    log=path.read_text()
    total=int(re.search(r'\[==========\] (\d+) tests from',log)[1])
    passed=int(re.search(r'\[  PASSED  \] (\d+) tests',log)[1])
    skipped=int(re.search(r'\[  SKIPPED \] (\d+) tests',log)[1])
    if passed+skipped!=total: raise ValueError('unexpected BasicTests outcome')
    return dict(discovered=total,passed=passed,skipped=skipped)


def run(a):
    left=load(a.stock)
    right=load(a.trial)
    result={'initial_stock':counts(left),'rechecked_missing_tool':[]}
    if a.retry:
        for name,record in load(a.retry).items():
            original=left[name]
            if (original['code']!='FAIL' or 'Exit Code: 127' not in original['output']
                or "c-index-test': command not found" not in original['output']):
                raise ValueError('retry was not a missing tool')
            if record['code']!='PASS': raise ValueError('unresolved retry')
            left[name]=record
            result['rechecked_missing_tool'].append(name)
    if left.keys()!=right.keys(): raise ValueError('different lit populations')
    changed=[name for name in left if left[name]['code']!=right[name]['code']]
    result.update(discovered=len(left),stock=counts(left),trial=counts(right),
                  different=changed,by_suite={},expected_failures=[])
    for name,row in left.items():
        group=name.split(' :: ')[-1].split('/')[0]
        table=result['by_suite'].setdefault(group,Counter())
        table[row['code']]+=1
        if row['code']=='XFAIL': result['expected_failures'].append(name)
    result['basic']=[basic(f) for f in a.basic]
    if changed or set(result['stock'])-{'PASS','XFAIL','UNSUPPORTED'}:
        raise ValueError('unexpected outcome '+str(changed[:10]))
    if result['basic'] and any(row!=result['basic'][0] for row in result['basic']):
        raise ValueError('different BasicTests outcomes')
    with a.output.open('x') as f: f.write(json.dumps(result,indent=2)+'\n')
    print(result['discovered'],result['stock'],len(changed),'differences')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for field in ('stock','trial','output'): p.add_argument(field,type=Path)
    p.add_argument('--retry',type=Path)
    p.add_argument('--basic',nargs='+',default=[],type=Path)
    run(p.parse_args())
