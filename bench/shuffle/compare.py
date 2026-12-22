"""Time an A/B/B/A comparison of shared-bank and scalar dispatch on a build worker."""
from pathlib import Path
import argparse
import json
import os
import statistics
import subprocess
from summarize import parse,demand

ROOT=Path(__file__).resolve().parents[2]


def run(args):
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    source=(ROOT/'src/dispatch.cpp').read_text()
    skipped='if (vector_values_==0U) return issue<'
    demand(source.count(skipped)==3,'unexpected dispatch implementation')
    generic='\n'.join(line for line in source.splitlines() if skipped not in line)+'\n'
    versions={}
    for tag,code in [('general',generic),('specialized',source)]:
        cpp=out/(tag+'.cpp')
        exe=out/tag
        cpp.write_text(code)
        directory=ROOT/'bench/shuffle'
        files=[directory/(f+'.cpp') for f in ('cases','audit','study')]
        subprocess.run([args.cxx,'-std=c++20','-O3','-DNDEBUG','-I',ROOT/'include',
                        cpp,*files,args.library.resolve(),'-o',exe],check=True)
        versions[tag]=exe
    batches=[]
    baseline=None
    for i,tag in enumerate(['general','specialized','specialized','general']):
        log=out/f'{i}.csv'
        with log.open('x') as data:
            subprocess.run([versions[tag],'open','60000','11799','sample'],check=True,stdout=data)
        rows=parse(log)['open']['results']
        report={arch:{k:series['slack']['ns'][k]['p50_ns'] for k in ('full','warm')}
                for arch,series in rows.items()}
        batches.append(dict(kernel=tag,measurements=report))
        counts=[s for s in log.read_text().splitlines() if not s.startswith('time,')]
        if baseline is None: baseline=counts
        demand(baseline==counts,'changes to decisions')
    medians={}
    for tag in versions:
        medians[tag]={}
        for arch in ('arm64','x86_64'):
            medians[tag][arch]={key:statistics.median(d['measurements'][arch][key]
                    for d in batches if d['kernel']==tag) for key in ('full','warm')}
    result=dict(development_graphs=60000,seed=11799,identical_non_timing_fields=True,
                units='ns per graph at median 200-graph batch',rounds=batches,median_of_medians=medians)
    (out/'results.json').write_text(json.dumps(result,indent=2)+'\n')
    print(medians)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library',type=Path,help='path to built libstx_priroda.a')
    parser.add_argument('out',type=Path)
    parser.add_argument('--cxx',default=os.environ.get('CXX','clang++'))
    run(parser.parse_args())
