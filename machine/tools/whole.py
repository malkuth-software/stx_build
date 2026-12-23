"""Static, equally weighted region totals. No runtime frequencies are inferred."""
import argparse
from collections import Counter
from pathlib import Path
import json
from audit import verify,bits
from collect import check
from corpus import ARCHES,UNITS
from survey import stream


def clock(arch,b,order):
    # Independent ordinary replay with issue counters. No path expansion
    # is needed when asking for one timing realization.
    issue,mem={'arm64':(2,1),'x86_64':(4,2)}[arch]
    verify(b,order)
    finish={}
    current=0
    predicate=0
    usage=Counter()
    for i in order:
        op=b['details']['ops'][i]
        due=max((finish[j] for j in bits(op['wait'])),default=0)
        if due>current:
            current=due
            usage.clear()
        k=op['service']
        ports={'issue':issue}
        if k in (3,4): ports['mem']=mem
        if k==4: ports['store']=1
        if k in (1,2): ports['heavy']=1
        if any(usage[p]==cap for p,cap in ports.items()):
            current+=1
            usage.clear()
        usage.update(ports.keys())
        finish[i]=current+op['ticks'][1]
        if op['predicate']: predicate=max(predicate,finish[i])
    return max(finish.values()),predicate


def total(a,arch):
    sums=Counter()
    for k,unit in enumerate(UNITS):
        stem=f'{k:02}-{arch}'
        entry=json.loads((a.selection/(stem+'.json')).read_bytes())
        check(entry['input']['source']==unit,'mismatched unit')
        for b,t,selected in zip(stream(a.capture,stem,'detail'),stream(a.capture,stem,'trial'),
                                entry['mask'],strict=True):
            if b['status']!='priced': continue
            sums['priced']+=1
            sums['branches']+=int(bool(b['predicate']))
            for label,row in [('stock',b),('unfiltered',t)]:
                f,p=clock(arch,b,row['actual'])
                value=row['actual_price']
                if 'skip' not in value:
                    check((f,p)==(value['after'],value['predicate_after']),'ordinary replay mismatch')
                sums[label+'_finish']+=f
                sums[label+'_predicate']+=p
                if (selected=='1')==(label=='unfiltered'):
                    sums['selected_finish']+=f
                    sums['selected_predicate']+=p
    return sums


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('capture','selection','out'):
        p.add_argument(k,type=Path)
    args=p.parse_args()
    data={arch:total(args,arch) for arch in ARCHES}
    print(data)
    args.out.write_text(json.dumps(data,indent=2)+'\n')
