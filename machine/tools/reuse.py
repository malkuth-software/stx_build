"""How far can exact cost descriptions travel between Clang translation units?

Hold out a complete source file at a time. Retain exact tuple equality for
each candidate. This measures a possible cache, without authorizing one.
"""
import argparse
from collections import Counter,defaultdict
import json
from pathlib import Path
from audit import compare,same_input
from collect import check
from corpus import ARCHES,UNITS
from survey import stream,improve,robust


def keys(row):
    ops=row['details']['ops']
    # Per-architecture tables. Site order is significant. Input release
    # and tail dates are zero for this adapter, so they need no encoding.
    core=tuple((x['prior'],x['wait'],x['service'],tuple(x['ticks'])) for x in ops)
    geometry=(row['predicate'],core)
    body=tuple((x['opcode'],tuple(x['classes']),
                tuple((o['name'],o['read'],o['def'],o['tied'],o['implicit']) for o in x['physical']))
               for x in ops)
    return geometry,(geometry,body,row['details'].get('exit'))


def describe(arch,base,trial):
    if not same_input(base,trial): return 'different'
    if base['actual']==trial['actual']: return 'no_change'
    d=compare(arch,base,base['actual'],trial['actual'])
    if 'skip' in d: return 'unknown'
    if not robust(d): return 'risk'
    if improve(d): return 'gain'
    return 'neutral'


class Table:
    def __init__(self):
        self.proposal={}
        self.hits=defaultdict(Counter)
        self.entry=defaultdict(Counter)
        self.order=defaultdict(set)

    def add(self,key,unit,outcome,base,trial):
        candidate=(tuple(base['candidate']),base['screen'])
        check(candidate==self.proposal.setdefault(key,candidate),'different price decisions')
        self.hits[key][outcome]+=1
        self.entry[key,unit][outcome]+=1
        self.order[key].add((tuple(base['actual']),tuple(trial['actual'])))

    def audit(self):
        result=Counter()
        result['keys']=len(self.proposal)
        result['different_orders_same_key']=sum(len(v)>1 for v in self.order.values())
        result['gain_and_risk_same_key']=sum(bool(v['gain'] and v['risk']) for v in self.hits.values())
        for (key,unit),local in self.entry.items():
            other=self.hits[key]-local
            result['seen']+=local.total()
            result['gain']+=local['gain']
            if not other: continue
            result['repeated_elsewhere']+=local.total()
            result['repeated_gains']+=local['gain']
            # No local results participate in this nomination. Count every
            # observation, including failed transfers and unchanged orders.
            if set(other)!={'gain'}: continue
            result['nominated']+=local.total()
            for k in ('gain','risk','neutral','no_change','different','unknown'):
                result['nominated_'+k]+=local[k]
        return result


def study(folder,arch):
    geometry=Table()
    descriptor=Table()
    for i,unit in enumerate(UNITS):
        stem=f'{i:02}-{arch}'
        baseline=stream(folder,stem,'detail')
        trial=stream(folder,stem,'trial')
        for b,t in zip(baseline,trial,strict=True):
            if b['status']!='priced': continue
            outcome=describe(arch,b,t)
            a,c=keys(b)
            geometry.add(a,unit,outcome,b,t)
            descriptor.add(c,unit,outcome,b,t)
    return dict(cost_graph=geometry.audit(),with_opcodes=descriptor.audit())


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('capture',type=Path)
    p.add_argument('output',type=Path)
    args=p.parse_args()
    report={arch:study(args.capture,arch) for arch in ARCHES}
    args.output.write_text(json.dumps(report,indent=2)+'\n')
    print(report)
