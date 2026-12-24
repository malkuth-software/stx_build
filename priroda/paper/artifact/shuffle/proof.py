"""Count the challenge, check both orderings and record an isolated compiler run.

Run from any directory after replay.sh. The count is an offline audit.
The production dispatcher never imports it or receives a witness.
"""
from collections import Counter,defaultdict
from pathlib import Path
import argparse
import csv
import hashlib
import json
import re

HERE=Path(__file__).resolve().parent
WORDS='low coefficient high input reference distance gain span error moment energy denominator adjustment response numerator ratio scaled residual score'.split()


def require(condition,message):
    if not condition: raise ValueError(message)


def read_graph():
    rows=(HERE/'input/scene.flow').read_text().splitlines()
    require(rows[1].endswith(' ordered i iiiii') and rows[-1]=='end 23','graph contract')
    blocks=[line.split() for line in rows[2:-1]]
    require(len(blocks)==len(WORDS),'graph extent')
    return [(b[0],int(b[2]),tuple(int(i) for i in b[3:])) for b in blocks]


def count(graph):
    # Merge prefixes with the same completed set. Count each peak
    # separately. No full permutation or schedule is materialized.
    n=len(graph)
    dependencies=[sum(1<<(v-5) for v in set(args) if v>=5) for _,_,args in graph]
    users=[sum(1<<i for i,(_,_,args) in enumerate(graph) if v in args) for v in range(n+5)]
    layer={0:Counter({5:1})}
    sizes=[1]
    edges=0
    for _ in graph:
        following=defaultdict(Counter)
        for mask,peaks in layer.items():
            for j,required in enumerate(dependencies):
                if mask&(1<<j) or required&~mask: continue
                next_mask=mask|(1<<j)
                edges+=1
                live=sum(1 for v,uses in enumerate(users)
                         if (v<5 or next_mask&(1<<(v-5))) and (uses&~next_mask or v==n+4))
                for p,number in peaks.items():
                    following[next_mask][max(p,live)]+=number
        layer=following
        sizes.append(len(layer))
    histogram=layer[(1<<n)-1]
    return dict(orders=sum(histogram.values()),sets=sum(sizes),layers=sizes,edges=edges,
                peak_histogram={str(k):v for k,v in sorted(histogram.items())})


def cost(graph,order,arch):
    require(sorted(order)==list(range(len(graph))),'incomplete permutation')
    width,ports=(2,1) if arch=='arm64' else (4,2)
    ready={v:0 for v in range(5)}
    live=set(ready)
    uses=Counter(v for _,_,args in graph for v in args)
    uses[23]+=1
    issue=reads=multiplies=now=0
    peak=5
    events=[]
    for i in order:
        kind,duration,inputs=graph[i]
        date=max([now]+[ready[v] for v in inputs])
        load=kind=='load'
        heavy=kind in ('mul','div')
        if date==now and (issue==width or (load and reads==ports) or (heavy and multiplies)): date+=1
        if date!=now: issue=reads=multiplies=0
        now=date
        issue+=1
        reads+=load
        multiplies+=heavy
        for v in inputs:
            uses[v]-=1
            if not uses[v]: live.remove(v)
        live.add(i+5)
        ready[i+5]=now+duration
        peak=max(peak,len(live))
        events.append([WORDS[i],now,now+duration,len(live)])
    require(live=={23},'output liveness')
    return dict(finish=ready[23],peak=peak,events=events)


def instructions(path):
    return [' '.join(line.split()[1:]) for line in path.read_text().splitlines()
            if re.match(r'^\s*[0-9a-f]+:\s+',line)]


def body(text):
    return text.split('# Machine code for function',1)[1].split('# End machine code',1)[0]


def summarize(folder):
    graph=read_graph()
    A=(folder/'before.body').read_bytes()
    B=(folder/'after.body').read_bytes()
    require(B==(folder/'isolated.body').read_bytes(),'isolated scheduler did not reproduce the pipeline')
    require(A==(folder/'control.body').read_bytes(),'disabled scheduler changed MIR')
    require((folder/'prod.o').read_bytes()==(folder/'traced.o').read_bytes(),'pass dumps changed object')
    dispatch=json.loads((folder/'dispatch.json').read_bytes())
    arch=dispatch['architecture']
    ir=(folder/'prod.ll').read_text()
    cpu=re.search(r'"target-cpu"="([^"]+)"',ir)[1]
    stages=[body((folder/f'stage-{k}.txt').read_text()) for k in ('before','after')]
    with (folder/'permutation.tsv').open() as f: changes=list(csv.DictReader(f,delimiter='\t'))
    require([r['name'] for r in changes]==WORDS,'site labels')
    order=[int(r['incoming_site']) for r in sorted(changes,key=lambda r:int(r['outgoing_site']))]
    original=cost(graph,list(range(19)),arch)
    llvm=cost(graph,order,arch)
    proposed=cost(graph,dispatch['candidate_order'],arch)
    for key,record in (('input',original),('candidate',proposed)):
        require(record['finish']==dispatch[key]['finish'] and
                [record['peak'],0,0]==dispatch[key]['peak'],'dispatcher mismatch')
    for key,record in (('scene',original),('scheduled',llvm)):
        test=json.loads((folder/(key+'.json')).read_bytes())
        require((test['finish'],test['local_peak'][0])==(record['finish'],record['peak']),'replay mismatch')
        with (folder/(key+'.csv')).open() as f:
            scored=[[int(r[k]) for k in ('start','finish','live_integer')] for r in csv.DictReader(f)]
        require(scored==[row[1:] for row in record['events']],'site price mismatch')
    checks=(folder/'checked.txt').read_text().splitlines()
    require(len(checks)==4 and all('116814 inputs matched' in line for line in checks),'arithmetic checks')
    stock=instructions(folder/'actual.lst')
    require(stock==instructions(folder/'isolated.lst')==instructions(folder/'before.lst'),'restart mismatch')
    data=dict(cpu=cpu,arch=arch,compiler=(folder/'versions.txt').read_text().splitlines()[0],
              count=count(graph),direct_stage_identical=stages[0]==stages[1],
              native_before=hashlib.sha256(A).hexdigest(),native_after=hashlib.sha256(B).hexdigest(),
              native_body_identical=A==B,native_assembly=stock,
              matches_stock={s:stock==instructions(folder/(s+'.lst')) for s in ('off','topdown','bottomup')},
              pre_ra=[s.strip().splitlines() for s in stages],
              checks=checks,unfolded_order=order,priroda_order=dispatch['candidate_order'],
              challenge=original,llvm_unfolded=llvm,priroda=proposed)
    path=folder/'summary.json'
    path.write_text(json.dumps(data,indent=2)+'\n')
    print(arch,cpu,data['count'],data['matches_stock'])
    for record in (original,llvm,proposed): print(record['finish'],record['peak'])


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    summarize(parser.parse_args().directory.resolve())
