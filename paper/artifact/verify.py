"""Audit the archived measurements using the Python standard library."""
from collections import Counter,defaultdict
import json
from pathlib import Path
import statistics

from check_native import report
from order import decode,graph,validate,require

DATA=Path(__file__).resolve().parent/'data'


def load(name):
    return json.loads((DATA/name).read_bytes())


def words(variant):
    return [decode(int(w,16),s) for w,s in zip(variant['words'],variant['assembly'])]


def check_workload(name,expected):
    prefix='compiler/'+name
    claims=load(prefix+'-summary.json')
    pairs=list(map(json.loads,(DATA/(prefix+'-pairs.jsonl')).read_bytes().splitlines()))
    require(claims['identical'] and len(pairs)==claims['measured_pairs']==expected,'incomplete output checks')
    by_round=defaultdict(list)
    first=defaultdict(Counter)
    for pair in pairs:
        require(pair['stock']['bytes']==pair['trial']['bytes'],'artifact length mismatch')
        by_round[pair['round']].append(pair)
        first[pair['name']][pair['first']]+=1
    require(len(first)==claims['commands'] and len(by_round)==claims['rounds'],'job count')
    require(all(row['stock']==row['trial']==claims['rounds']//2 for row in first.values()),'ordering')
    for field in ('instructions','cycles','wall_ns'):
        reductions=[]
        for jobs in by_round.values():
            require(len({j['name'] for j in jobs})==claims['commands'],'missing job')
            base=sum(row['stock'][field] for row in jobs)
            trial=sum(row['trial'][field] for row in jobs)
            reductions.append(100*(1-trial/base))
        target=claims['by_group']['all'][field]['median_reduction_pct']
        require(abs(statistics.median(reductions)-target)<1e-9,'median')
    print(name,len(pairs),'compiler pairs verified')


def main():
    for f in ('orders.json','pipelines.json','diagnosis.json'):
        left=load(f)
        right=load('llvm23/'+f)
        for rec in (left,right):
            if isinstance(rec,dict):
                rec.pop('clang',None)
                rec.pop('mca',None)
        require(left==right,'reproduction mismatch '+f)
    plans=load('orders.json')['records']
    table=load('pipelines.json')
    require(len(plans)==3 and len(table)==27,'unexpected execution matrix')
    for case in plans:
        variants=case['variants']
        stock=words(variants['stock'])
        uses,output=graph(stock)
        control=words(variants['control'])
        chosen=words(variants['scheduled'])
        validate(control,stock,uses,output,list(range(len(stock))))
        validate(chosen,stock,uses,output,case['order'])
        require([control[i].word for i in case['order']]==[s.word for s in chosen],'different words')
        for v,arm in variants.items():
            for cpu,model in arm['models'].items():
                ref,=[row for row in table if (row['label'],row['variant'],row['cpu'])==(case['label'],v,cpu)]
                require(all(ref['default'][k]==model[k] for k in ('cycles','issue')),'pipeline mismatch')
                if cpu!='apple-m4': require(ref['inorder']==ref['default'],'unexpected reorder')
    d=load('diagnosis.json')
    require([v['cycles'] for v in d['interventions'].values()]==[31,31,27,27],'load intervention')
    require([v['issue'] for v in d['probes'].values()]==[[0,5],[0,0]],'writeback intervention')
    require(report(DATA/'native.csv')==load('native.json'),'native timings')
    print('Matched 27 pipeline records, two LLVM versions, four interventions and native timing summaries')
    for label,n in [('confirm',128),('merged',168),('headers',96)]: check_workload(label,n)
    require(load('compiler/product.json')['identical_executable'],'product mismatch')


if __name__=='__main__': main()
