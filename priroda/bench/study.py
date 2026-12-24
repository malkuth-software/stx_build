#!/usr/bin/env python3
"""Reproduce the ordered-stream study from a stx_analysis scan made with --keep.

Runs only when explicitly invoked. The output tree contains private local
observations. Only the numeric rollups and reviewed benchmark names belong in
evidence. No source, module cache, command database or machine path is exported.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import csv
import json
import statistics
import subprocess


def summary(paths):
    counts={}
    times=[]
    names=('import_ns','pack_ns','open_ns')
    for path in paths:
        with path.open() as f:
            rows=list(csv.DictReader(f))
        if not rows: raise ValueError('empty corpus')
        if [int(r['index']) for r in rows]!=list(range(len(rows))):
            raise ValueError('missing or out-of-order unit')
        current={k:sum(int(row[k]) for row in rows) for k in rows[0] if
                 k not in names+('index','body','call','gap','longest','longest_mobile')}
        current['units']=len(rows)
        current['longest']=max(int(r['longest']) for r in rows)
        current['largest_moved_block']=max(int(r['longest_mobile']) for r in rows)
        current['dictionary_hits']=current['bodies']-current['encodings']
        if counts and current!=counts: raise ValueError('logical results differ across runs')
        counts=current
        times.append({k:sum(int(r[k]) for r in rows) for k in names})
    return dict(counts=counts,times=times,medians={k:statistics.median(t[k] for t in times) for k in names})


def run(args):
    out=args.out.resolve()
    out.mkdir(exist_ok=False,parents=True)
    flows=out/'flow'
    flows.mkdir()
    inputs=[json.loads(line) for line in (args.scan/'index.ndjson').read_text().splitlines()]
    bodies={}
    for record in inputs:
        if 'facts' not in record: raise ValueError('incomplete scan')
        stem=Path(record['facts']).stem
        if not stem.isdecimal() or stem in bodies: raise ValueError('wrong or duplicate unit')
        bodies[stem]=record['file']
    keys=sorted(bodies)
    def export(stem):
        bitcode=args.scan/(stem+'.bc')
        with (flows/(stem+'.flow')).open('xb') as f:
            subprocess.run([args.flow,bitcode],check=True,timeout=240,stdout=f)
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        list(executor.map(export,keys))
    reports={}
    for i in range(3):
        for arch in ('arm64','x86_64'):
            with (out/f'{arch}-{i}.csv').open('x') as output:
                subprocess.run([args.build/'priroda-corpus',arch,*(flows/(k+'.flow') for k in keys)],
                               stdout=output,timeout=900,check=True)
    for arch in ('arm64','x86_64'):
        reports[arch]=summary(sorted(out.glob(f'{arch}-*.csv')))
        if len(keys)>=16:
            for label,units in [('even',[keys[i*len(keys)//16] for i in range(16)]),
                                ('detail',[k for k in keys if any(bodies[k].endswith(f) for f in (
                                    '/Serialization/ASTWriter.cpp','/AST/ByteCode/Interp.cpp','/Sema/SemaExpr.cpp'))])]:
                if not units: continue
                images=[]
                for k in units:
                    image=out/f'{arch}-{k}.dna'
                    if not image.exists():
                        subprocess.run([args.build/'stx-priroda','encode',arch,flows/(k+'.flow'),image],
                                       stdout=subprocess.DEVNULL,check=True,timeout=240)
                    images.append(image)
                (out/f'{arch}-{label}.json').write_text(json.dumps([Path(bodies[k]).name for k in units],indent=2)+'\n')
                with (out/f'{arch}-{label}.csv').open('x') as output:
                    subprocess.run([args.build/'priroda-queries',*images],stdout=output,check=True,timeout=240)
    (out/'rollup.json').write_text(json.dumps(reports,indent=2)+'\n')


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('scan',type=Path)
    parser.add_argument('out',type=Path)
    parser.add_argument('--flow',required=True,type=Path)
    parser.add_argument('--build',required=True,type=Path)
    parser.add_argument('--jobs',type=int,default=2)
    args=parser.parse_args()
    if not 1<=args.jobs<=6: parser.error('workers outside limits')
    run(args)
