#!/usr/bin/env python3
"""Worker-only range query control. Build two sources differing in the maximum operation."""
import argparse
import csv
import json
import statistics
from pathlib import Path
import subprocess

ROOT=Path(__file__).resolve().parents[1]


def run(out,cxx):
    out.mkdir(parents=True,exist_ok=False)
    text=(ROOT/'src/encoder.cpp').read_text()
    previous=(ROOT/'bench/range_control.inc').read_text()
    prefix=text[:text.index('void Encoder::prepare_maxima()')]
    suffix=text[text.index('Quote Encoder::price('):]
    (out/'A.cpp').write_text(prefix+previous+'\n'+suffix)
    (out/'B.cpp').write_text(text)
    for mode in 'AB':
        subprocess.run([cxx,'-std=c++20','-O3','-DNDEBUG','-I',ROOT/'include',out/(mode+'.cpp'),
                         ROOT/'bench/latency.cpp','-o',out/mode],check=True,timeout=180)
    results=[]
    expected={}
    for i,mode in enumerate('ABBA'):
        target=out/f'run-{i}.csv'
        with target.open('w') as log: subprocess.run([out/mode],stdout=log,timeout=180,check=True)
        with target.open() as f: data=list(csv.DictReader(f))
        for sample in data:
            k=(sample['sites'],sample['round'])
            if expected.setdefault(k,sample['checksum'])!=sample['checksum']:
                raise RuntimeError('price or occupancy mismatch')
        for n in sorted({int(r['sites']) for r in data}):
            rows=[r for r in data if int(r['sites'])==n]
            results.append(dict(size=n,mode=mode,run=i,architecture=rows[0]['architecture'],
                                batches=len(rows),queries=int(rows[0]['queries']),
                                **{k:statistics.median(float(r[k]) for r in rows)
                                   for k in ['move_ns','edge_ns','retime_ns','pressure_ns']}))
    (out/'paired.json').write_text(json.dumps(results,indent=2)+'\n')
    print([r for r in results if r['size']==1048576])


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('out',type=Path)
    p.add_argument('--cxx',default='clang++')
    args=p.parse_args()
    run(args.out.resolve(),args.cxx)
