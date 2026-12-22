"""Audit a complete output from priroda-million and emit derived statistics."""
import argparse
import csv
import json
from pathlib import Path

MODES=('longest','conserve','slack')
ARCHES=('arm64','x86_64')
CLOCKS=('full','warm','single')
MISSING=2**32-1


def demand(test,message):
    if not test:
        raise ValueError(message)


def percent(count,n):
    return round(100*count/n,5) if n else None


def grade(rows,per_size):
    demand([r['length'] for r in rows]==list(range(10,30)),'missing size')
    for r in rows:
        n=r['count']
        demand(n==per_size and 0<=r['joint']<=r['optimal']<=r['complete']<=n,'bad counts')
        demand(r['complete']==r['met_witness']+r['over'],'witness accounting')
        demand(r['optimal']==r['recovered']+r['kept'],'recovery accounting')
        demand(r['joint_recovered']<=n-r['input_joint'],'joint accounting')
        demand(r['repaired']<=n-r['feasible_input'],'repair accounting')
        demand(r['output_time']>=r['bound_time'],'inadmissible finish')
    skip=('length','order_tag','worst_id','worst_gap')
    s={key:sum(row[key] for row in rows) for key in rows[0] if key not in skip}
    worst=max(rows,key=lambda row:row['worst_gap'])
    s.update(worst_gap=worst['worst_gap'],worst_id=worst['worst_id'] if worst['worst_gap'] else None)
    n=s['count']
    s.update(blocked=n-s['complete'],nontrivial=n-s['input_joint'],
             finish_percent=percent(s['optimal'],n),joint_percent=percent(s['joint'],n),
             recovery_percent=percent(s['recovered'],n-s['input_optimal']),
             joint_recovery_percent=percent(s['joint_recovered'],n-s['input_joint']),
             within_one_percent=percent(s['near'],n),witness_percent=percent(s['met_witness'],n),
             mean_peak=round(s['peak']/s['complete'],4) if s['complete'] else None)
    return s


def clock(row,n):
    values=list(map(int,row[2:]))
    batches,size,total,*stats=values
    demand(len(stats)==5 and stats==sorted(stats) and batches==n//200,'time accounting')
    demand(size==(1 if row[1]=='single' else 200),'wrong batch size')
    result=dict(samples=batches,graphs_per_sample=size,mean_ns=round(total/(batches*size),2))
    for name,v in zip(('p50_ns','p90_ns','p95_ns','p99_ns','max_ns'),stats):
        result[name]=round(v/size,2)
    return result


def parse(path):
    reports={}
    with path.open() as file:
        rows=iter(csv.reader(file))
        for head in rows:
            demand(head[0]=='sample' and len(head)==10,'sample header')
            pop=head[1]
            demand(pop in ('open','certified') and pop not in reports,'population')
            n,seed,proposals,discarded,duplicates,unchanged,tag=map(int,head[2:9])
            demand(proposals==discarded+duplicates+n,'missing proposals')
            demand(pop=='certified' or not discarded,'unexplained filtering')
            report=dict(graphs=n,seed=seed,proposals=proposals,uncertified_or_no_fork=discarded,
                        duplicate_or_excluded=duplicates,identity_scrambles=unchanged,
                        geometry_digest=str(tag),encoder_check=head[9],results={})
            reports[pop]=report
            fields=next(rows)
            demand(fields[0]=='fields','column header')
            for arch in ARCHES:
                runs=report['results'][arch]={}
                for name in MODES:
                    s=next(rows)
                    demand(s[:3]==['series',arch,name],'wrong or missing series')
                    bins=[]
                    for _ in range(20):
                        row=next(rows)
                        demand(row[0]=='bin' and len(row)==len(fields),'missing bin')
                        bins.append(dict(zip(fields[1:],map(int,row[1:]))))
                    total=grade(bins,n//20)
                    if pop=='certified':
                        demand(total['optimal']==total['met_witness'],'not a tight bound')
                    rates={}
                    for kind in CLOCKS:
                        row=next(rows)
                        demand(row[:2]==['time',kind],'missing time')
                        rates[kind]=clock(row,n)
                    runs[name]=dict(total=total,ns=rates,
                         first=dict(zip(('miss','block','regression'),(int(x) if int(x)!=MISSING else None for x in s[3:]))),
                         by_size=bins)
    demand(bool(reports),'empty data')
    return reports


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('file',type=Path)
    p.add_argument('--json',type=Path)
    p.add_argument('--compare',type=Path,help='validate every non-timing field across two runs')
    args=p.parse_args()
    results=parse(args.file)
    if args.compare:
        other=parse(args.compare)
        for data in (results,other):
            for pop in data.values():
                for group in pop['results'].values():
                    for row in group.values(): row.pop('ns')
        demand(results==other,'non-timing fields differ')
        print('all non-timing fields and order tags match')
        results=parse(args.file)
    if args.json:
        with args.json.open('x') as out: json.dump(results,out,indent=2)
    for name,pop in results.items():
        print(name,pop['graphs'],'graphs, proposals',pop['proposals'],'duplicates',pop['duplicate_or_excluded'])
        print('arch rule finish joint joint_recovery% met_witness blocked regressed full_ns warm_ns p95_single_ns')
        for arch,rules in pop['results'].items():
            for rule,row in rules.items():
                s=row['total']
                times=row['ns']
                print(arch,rule,s['optimal'],s['joint'],s['joint_recovery_percent'],s['met_witness'],
                      s['blocked'],s['regressed'],times['full']['mean_ns'],times['warm']['mean_ns'],
                      times['single']['p95_ns'])


if __name__=='__main__':
    main()
