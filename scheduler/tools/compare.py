"""One fixed live selection policy. No profiles or nominated region lists."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import subprocess
from corpus import UNITS,ARCHES,cg,digest,env


def check(value,why):
    if not value:
        raise ValueError(why)


def inputs(root):
    jobs=json.loads((root/'index.json').read_bytes())
    check([(r['source'],r['arch']) for r in jobs]==[(u,a) for u in UNITS for a in ARCHES],'different corpus')
    for i,j in enumerate(jobs):
        check(j['file']==f"{i//2:02}-{j['arch']}.bc" and digest(root/j['file'])==j['digest'],'input changed')
    return jobs


# Leading numbers of a READY record. The final listing follows them.
FIELDS=26


def trace(log):
    for row in log.splitlines():
        check(row.startswith(b'READY '),row[:180])
        parts=list(map(int,row[6:].split()))
        n=parts[0]
        check(n==len(parts)-FIELDS and sorted(parts[FIELDS:])==list(range(n)),'bad permutation')
        yield parts


def inspect(base,live,arch):
    totals=Counter()
    for a,b in zip(trace(base),trace(live),strict=True):
        n,reason,picks,choices,changed_first,old,edges,pred,mem,alias,strays,verdict=b[:12]
        before,before_up,plan,plan_up,after,after_up=b[12:18]
        values,integer,vector,unknown,quick,extended,vquick,vextended=b[18:FIELDS]
        check((a[0],a[1],a[6])==(n,reason,edges),'input region changed')
        check(old==0 and picks==n and a[2]==0,'unexpected selector')
        totals['regions']+=1
        totals['nodes']+=n
        totals['prices' if reason==0 else 'stable']+=1
        totals['priced_nodes' if reason==0 else 'stable_nodes']+=n
        totals['priced_choices' if reason==0 else 'stable_choices']+=choices
        totals['changed_orders']+=int(a[FIELDS:]!=b[FIELDS:])
        totals['changed_priced']+=int(reason==0 and a[FIELDS:]!=b[FIELDS:])
        totals['changed_first']+=changed_first
        totals['choices']+=choices
        totals['original_comparisons']+=a[5]
        totals['live_original_comparisons']+=old
        totals['picks']+=picks
        totals['hard_edges']+=edges
        totals['strayed_picks']+=strays
        if reason==0:
            totals[('improved','equal','rejected')[verdict]]+=1
            for name,low,high in (('incoming',before,before_up),('planned',plan,plan_up),
                                  ('live',after,after_up),('original',a[16],a[17])):
                totals[name+'_ticks']+=low
                totals[name+'_ticks_padded']+=high
        totals['local_values']+=values
        totals['regions_over_integer_budget']+=int(integer>(8 if arch=='arm64' else 6))
        totals['regions_over_vector_budget']+=int(vector>(8 if arch=='arm64' else 4))
        totals['regions_with_unclassified_values']+=int(unknown!=0)
        totals['integer_ticks']+=quick
        totals['integer_ticks_padded']+=extended
        totals['vector_ticks']+=vquick
        totals['vector_ticks_padded']+=vextended
        if reason==0:
            totals['branch_inputs']+=pred
            totals['memory']+=mem
            totals['possible_alias_edges']+=alias
    check(totals['regions']>0,'missing records')
    return totals


def assembly(path):
    totals=Counter(spill=0,reload=0)
    pattern=re.compile(r'[;#]\s+(\d+)-byte (?:Folded )?(Spill|Reload)\b')
    with path.open() as f:
        for s in f:
            m=pattern.search(s)
            if m: totals[m[2].lower()]+=1
    return totals


def compile_asm(a,job,mode,out):
    cmd=cg(a.probe,job,a.corpus,out)
    cmd[cmd.index('-c')]='-S'
    p=subprocess.run(cmd,capture_output=True,timeout=600,env=env(mode))
    if p.returncode:
        (a.out/'failure.log').write_bytes(p.stderr)
        raise ValueError(p.stderr[-750:])
    return p.stderr,assembly(out)


def generate(a,job,mode,dest):
    compiler=a.stock if mode=='stock' else a.probe
    cmd=cg(compiler,job,a.corpus,dest,verify=False)
    subprocess.run(cmd,check=True,timeout=600,env=env(mode))
    return digest(dest)


def collect(a):
    a.out.mkdir(parents=True,exist_ok=a.resume)
    tools=dict(stock=digest(a.stock),probe=digest(a.probe))
    identity=a.out/'identity.json'
    if identity.exists(): check(json.loads(identity.read_bytes())==tools,'changed compiler')
    identity.write_text(json.dumps(tools))
    rows=[]
    for job in inputs(a.corpus):
        stem=job['file'][:-3]
        record=a.out/(stem+'.json')
        if record.exists():
            info=json.loads(record.read_bytes())
            check(info['input']==job,'changed input')
        else:
            print('running',stem,flush=True)
            path=a.out/'code.s'
            reference,original=compile_asm(a,job,'observe',path)
            active,after=compile_asm(a,job,'audit',path)
            decisions=inspect(reference,active,job["arch"])
            hashes={}
            for mode in ('stock','live'):
                dest=a.out/(stem+'-'+mode+'.o')
                hashes[mode]=generate(a,job,mode,dest)
            info=dict(input=job,counts=decisions,stock=original,live=after,hashes=hashes)
            record.write_text(json.dumps(info,indent=2)+'\n')
        print(stem,info['counts']['choices'],info['counts']['changed_orders'],flush=True)
        rows.append(dict(unit=job['source'],arch=job['arch'],counts=info['counts'],stock=info['stock'],
                         live=info['live'],changed=info['hashes']['stock']!=info['hashes']['live']))
    report={}
    for arch in ARCHES:
        items=[x for x in rows if x['arch']==arch]
        totals={name:Counter() for name in ('counts','stock','live')}
        for row in items:
            for name,stats in totals.items(): stats.update(row[name])
        report[arch]=dict(**totals,units=items)
    (a.out/'live.json').write_text(json.dumps(report,indent=2)+'\n')
    for key,v in report.items(): print(key,v['counts'],v['stock'],v['live'])


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('stock','probe','corpus','out'):
        p.add_argument(key,type=Path)
    p.add_argument('--resume',action='store_true')
    collect(p.parse_args())
