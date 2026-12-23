#!/usr/bin/env python3
"""Price a compilation database scan at three levels with observed block counts."""
import argparse
from collections import Counter,defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from dna import tool
from stx.rollup import rollup


def read_counts(stream,versions=None):
    """Read the counter-only text format from llvm-profdata merge --text."""
    seen=set()
    for line in stream:
        tag=line.strip()
        if not tag: continue
        match=re.fullmatch(r'stx\.(\d+)\.(\d+)',tag)
        if not match:
            raise ValueError('expected only stx-count instrumentation')
        unit,fn=map(int,match.groups())
        if (unit,fn) in seen: raise ValueError('duplicate counter identity')
        seen.add((unit,fn))
        if stream.readline().strip()!='# Func Hash:':
            raise ValueError('unexpected counter format')
        signature=int(stream.readline())
        if not 1<=signature<=(1<<56)+1: raise ValueError('invalid module identifier')
        if versions is not None and versions.setdefault(unit,signature)!=signature:
            raise ValueError('mixed instrumented revisions')
        if stream.readline().strip()!='# Num Counters:': raise ValueError('counter header')
        size=int(stream.readline())
        if not 1<=size<=262144 or stream.readline().strip()!='# Counter Values:':
            raise ValueError('counter extent')
        visits=[int(stream.readline()) for _ in range(size)]
        if any(v<0 or v>=2**64 for v in visits): raise ValueError('invalid counter')
        yield unit,fn,visits


def module_identity(path):
    with path.open('rb') as stream:
        digest=hashlib.file_digest(stream,'sha256').digest()
    return 2+int.from_bytes(digest[:7],'big')


def profiles(files,scan,units,legacy):
    if not 1<=len(files)<=128: raise ValueError('pass one to 128 profile inputs')
    counts=defaultdict(dict)
    revisions={}
    for sample,path in enumerate(files):
        with path.open() as stream:
            for unit,fn,hits in read_counts(stream,revisions):
                key=counts[unit]
                for pos,times in enumerate(hits):
                    if not times: continue
                    item=key.setdefault((fn,pos),[0]*len(files))
                    item[sample]=times
    if not revisions: raise ValueError('no instrumented modules')
    for unit,tag in revisions.items():
        if unit not in units: raise ValueError('unknown instrumented module')
        if tag==1:
            if not legacy: raise ValueError('unversioned profile, rebuild the instrumented image')
            continue
        if tag!=module_identity(scan/units[unit].with_suffix('.bc')):
            raise ValueError(f'unit {unit} was instrumented from a different input')
    return counts


def origin(site):
    file=site.get('file','').replace('\\','/').split('/')[-1]
    return [file,site.get('line',0),site.get('column',0)]


def describe(facts,hot):
    functions={f for f,b in hot}
    matched={}
    with facts.open('rb') as data:
        for fid,raw in enumerate(data):
            if fid not in functions: continue
            if len(raw)>64<<20: raise ValueError('oversized function')
            fn=json.loads(raw)
            if fn['format']!=1: raise ValueError('unknown graph format')
            records=defaultdict(list)
            for site in fn['sites']:
                if (fid,site['block']) in hot: records[site['block']].append(site)
            for b,ops in records.items():
                direct=[s['callee'] for s in ops if 'callee' in s and not s['callee'].startswith('llvm.')]
                matched[(fid,b)]=dict(symbol=fn['function'],targets=direct,
                    call_sites={i:v['callee'] for i,v in enumerate(ops) if 'callee' in v},
                    locations=[origin(v) for v in ops],kinds=[v['kind'] for v in ops],
                    ops=[v['op'] for v in ops])
    if matched.keys()!=hot.keys(): raise ValueError('profile and function ordinals disagree')
    return matched


def hints(path,matched,estimates):
    if not estimates: return ''
    body=-1
    rows=[]
    ops={}
    active=False
    with path.open() as code:
        for line in code:
            if line.startswith('body '):
                body+=1
                name=line.split()[1]
                tag=re.fullmatch(r'f(\d+)\.b(\d+)',name)
                if not tag: raise ValueError('unexpected module labels')
                fn,block=map(int,tag.groups())
                ops=matched.get((fn,block),{}).get('call_sites',{})
                index=0
                active=True
            elif line.startswith('end'):
                active=False
            elif active:
                if line.startswith('external ') and index in ops:
                    cost=estimates.get((fn,ops[index]))
                    if cost: rows.append(f'{body} {index} {cost}\n')
                index+=1
    return ''.join(rows)


def frame_cost(row,results):
    """Rebase inclusive pairs to each local call site before applying visit counts."""
    if len(results)!=row['body']: raise ValueError('out of order frame prices')
    selected=[]
    prior=[]
    for phase,name in enumerate(('frames_before','frames_after')):
        data=row[name]
        price=data['pairs']
        prior.append(price)
        if price is None:
            if data['complete']: raise ValueError('missing frame charge')
            selected.append(None)
            continue
        if not data['complete'] or len(price)!=2: raise ValueError('incorrect frame shape')
        adjusted=list(price)
        for _,callee in row['bindings']:
            if not 0<=callee<len(results): raise ValueError('unbound frame price')
            sub=results[callee][phase]
            if sub is None: raise ValueError('incomplete child under complete parent')
            adjusted[0]-=sub[0]
            adjusted[1]-=sub[1]
        if min(adjusted)<0: raise ValueError('negative local frame charge')
        selected.append(adjusted)
    results.append(prior)
    return selected


def records(args,path,arch,guidance):
    # Stage one module at a time. Failed parses leave no completed summary.
    with tempfile.TemporaryFile() as out:
        command=[tool('stx-hierarchy',args),arch,path,'--verify']
        if guidance: command.append('--guide')
        if args.frames: command.append('--frames')
        subprocess.run(command,check=True,input=guidance.encode('ascii'),stdout=out,timeout=900)
        out.seek(0)
        prices=[]
        for index,line in enumerate(out):
            if len(line)>64<<20: raise ValueError('oversized report')
            row=json.loads(line)
            if not row['verified'] or row['body']!=index: raise ValueError('unverified body')
            match=re.fullmatch(r'f(\d+)\.b(\d+)',row['label'])
            if not match: raise ValueError('use a default stx-flow export of this scan')
            if args.frames: row['own_pairs']=frame_cost(row,prices)
            yield tuple(map(int,match.groups())),row


def account(total,row,w):
    before=row['own_before']
    after=row['own_after']
    micro=row['inherited']-row['micro']
    groups=row['micro']-row['groups']
    calls=row['groups']-row['after']
    if min(micro,groups,calls)<0 or micro+groups+calls!=before-after:
        raise ValueError('double charge or negative saving')
    total['visits']+=w
    total['events']+=w*row['sites']
    total['before']+=w*before
    total['after']+=w*after
    total['micro']+=w*micro
    total['group']+=w*groups
    total['calls']+=w*calls
    total['moved_calls']+=w*row['call_moves']
    total['bindings']+=w*len(row['bindings'])
    total['conditional']+=w*int(row['opaque']!=0)
    total['without_pressure_proof']+=w*int(not row['fits_known'])
    total['changed']+=w*int(bool(row['order']))
    total['time_certificates']+=w*int(row['finish_certified'])
    total['joint_certificates']+=w*int(row['joint_certified'])
    total['guided_calls']+=w*row['guided']
    if 'own_pairs' in row:
        first,second=row['own_pairs']
        if first is None or second is None:
            total['unpriced_frame_visits']+=w
        else:
            total['priced_frame_visits']+=w
            for k,bank in enumerate(('integer','vector')):
                total[bank+'_pairs_before']+=w*first[k]
                total[bank+'_pairs_after']+=w*second[k]


def process(args,unit,path,facts,hot,arch,totals,output,estimates):
    matched=describe(facts,hot) if hot else {}
    guidance=hints(path,matched,estimates)
    observed=set()
    for key,row in records(args,path,arch,guidance):
        account(totals['static'],row,1)
        totals['depths'][row['depth']]+=1
        for level in ['leaves','islands','calls']:
            totals[level].update(row[level])
        if key not in hot: continue
        observed.add(key)
        m=matched[key]
        if row['sites'] not in (len(m['ops']),len(m['ops'])+1): raise ValueError('observed block mismatch')
        visits=hot[key]
        hits=sum(visits)
        account(totals['weighted'],row,hits)
        for sample,w in enumerate(visits):
            if w: account(totals['workloads'][sample],row,w)
        totals['observed']+=1
        f,b=key
        data=dict(unit=unit,function=f,block=b,hits=hits,samples=visits,
                  local_saving=(row['own_before']-row['own_after'])*hits,
                  macro_saving=(row['micro']-row['after'])*hits,
                  local_work=row['own_before']*hits,**row,**m)
        output.write(json.dumps(data,separators=(',',':'))+'\n')
    if observed!=hot.keys(): raise ValueError('profile includes an unmapped active block')


def scan(args,files,counts,units,dest,advice,feedback):
    dest.mkdir(parents=True,exist_ok=False)
    totals=dict(static=Counter(),weighted=Counter(),depths=Counter(),leaves=Counter(),
                islands=Counter(),calls=Counter(),observed=0,units=len(units),architecture=args.arch,
                samples=[p.name for p in files],workloads=[Counter() for _ in files])
    if args.frames: totals['storage']='save_across_calls'
    with (dest/'observed.jsonl').open('x') as log,tempfile.TemporaryDirectory() as temp:
        for index,(unit,name) in enumerate(sorted(units.items()),1):
            if args.flows:
                path=args.flows/name.with_suffix('.flow')
            else:
                path=Path(temp)/'work.flow'
                with path.open('wb') as output:
                    subprocess.run([tool('stx-flow',args),args.scan/name.with_suffix('.bc')],
                                   stdout=output,check=True,timeout=300)
            process(args,unit,path,args.scan/name,counts.get(unit,{}),args.arch,totals,log,advice.get(unit,{}))
            if index%50==0 or index==len(units):
                print(index,totals['static']['visits'],totals['observed'],flush=True)
    (dest/'summary.json').write_text(json.dumps(totals,indent=2)+'\n')
    next_pass={} if feedback else None
    costs=rollup(dest,advice=next_pass)
    (dest/'nested.json').write_text(json.dumps(costs,indent=2)+'\n')
    print(json.dumps(totals['weighted']))
    return next_pass


def run(args):
    files=sorted(args.profiles.glob('*.txt'))
    units={}
    for row in map(json.loads,(args.scan/'index.ndjson').read_text().splitlines()):
        name=Path(row['facts'])
        if name.name!=str(name) or not name.stem.isdecimal(): raise ValueError('bad compilation index')
        k=int(name.stem)
        if k in units: raise ValueError('duplicate unit')
        units[k]=name
    counts=profiles(files,args.scan,units,args.accept_unversioned)
    guidance=scan(args,files,counts,units,args.output,{},args.feedback)
    if args.feedback:
        scan(args,files,counts,units,args.output/'guided',guidance,False)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('scan',type=Path)
    parser.add_argument('profiles',type=Path)
    parser.add_argument('output',type=Path)
    parser.add_argument('--flows',type=Path,help='matching pre-exported directory, one .flow per unit')
    parser.add_argument('--arch',required=True,choices=['arm64','x86_64'])
    parser.add_argument('--feedback',action='store_true',help='feed observed external costs back into caller priorities')
    parser.add_argument('--frames',action='store_true',
                        help='allow and count saves at known call boundaries, by register bank')
    parser.add_argument('--accept-unversioned',action='store_true',
                        help='only for the original controlled study with ordinal-only counters')
    parser.add_argument('--stx-flow',type=Path)
    parser.add_argument('--stx-hierarchy',type=Path)
    args=parser.parse_args()
    try: run(args)
    except (OSError,ValueError,subprocess.SubprocessError,KeyError) as error: parser.error(str(error))


if __name__=='__main__': main()
