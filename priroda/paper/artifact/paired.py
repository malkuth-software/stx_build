#!/usr/bin/env python3
"""Test an issue-policy change with the decoded sequence and target held fixed."""
from pathlib import Path
import argparse
import json
import subprocess


def run(a):
    original=json.loads(a.orders.read_bytes())
    fresh=[]
    for row in original['records']:
        for kind,inputs in row['variants'].items():
            for cpu,grade in inputs['models'].items():
                p=subprocess.run([a.pipeline,cpu,*inputs['words']],capture_output=True,timeout=15,check=True)
                values=json.loads(p.stdout)
                base=values['default']
                ordered=values['inorder']
                if base['cycles']!=grade['cycles'] or base['issue']!=grade['issue']:
                    raise ValueError(f'driver and llvm-mca disagree on {row["label"]} {kind} {cpu}')
                if cpu.startswith('cortex-') and (values['window'] or ordered!=base):
                    raise ValueError('the two pipelines must coincide on an in-order model')
                if ordered['issue']!=sorted(ordered['issue']): raise ValueError('issue order')
                fresh.append(dict(label=row['label'],variant=kind,cpu=cpu,**values))
                if cpu=='apple-m4':
                    print(row['label'],kind,'default',base['cycles'],'in order',ordered['cycles'])
    with a.output.open('x') as stream: stream.write(json.dumps(fresh,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('pipeline',type=Path)
    p.add_argument('orders',type=Path)
    p.add_argument('output',type=Path)
    run(p.parse_args())
