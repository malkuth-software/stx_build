"""Validate the portable evidence against the challenge and compiler audit."""
from collections import deque
import json
from pathlib import Path

from proof import count,cost,read_graph,require

DATA=Path(__file__).resolve().parents[1]/'data'


def read(f):
    return json.loads((DATA/f).read_bytes())


def restore(records):
    front=[]
    back=deque()
    for entry in records:
        if entry['from_top']: front.append(entry['node'])
        else: back.appendleft(entry['node'])
    return front+list(back)


def check():
    graph=read_graph()
    counts=count(graph)
    require(counts['orders']==10000000 and counts['sets']==249 and counts['edges']==696,'prefix counts')
    require(counts['peak_histogram']=={'5':790016,'6':5680192,'7':3087296,'8':442496},'liveness')
    expected={'arm64':[(43,7),(43,7),(36,5)],'x86_64':[(40,7),(38,6),(35,5)]}
    for arch in expected:
        doc=read('shuffle/'+arch+'/summary.json')
        require(counts==doc['count'] and arch==doc['arch'],'wrong input')
        same=arch=='arm64'
        require(doc['native_body_identical']==same,'ordinary machine body')
        require((doc['native_before']==doc['native_after'])==same,'native body digest')
        require((doc['pre_ra'][0]==doc['pre_ra'][1])==same,'compiler pass trace')
        require(doc['matches_stock']['off']==same,'disabled-pass control')
        orders=[list(range(19)),doc['unfolded_order'],doc['priroda_order']]
        for i,kind in enumerate(('challenge','llvm_unfolded','priroda')):
            replay=cost(graph,orders[i],arch)
            require(replay==doc[kind] and (replay['finish'],replay['peak'])==expected[arch][i],kind)
        require(len(doc['checks'])==4 and all('116814 inputs matched' in s for s in doc['checks']),'oracle')
    arm=read('shuffle/arm64/summary.json')
    traces=read('shuffle/arm64/choices.json')
    selected=traces['apple-m1-default']
    require(all(x['identical'] for x in traces.values()),'logging altered an object')
    require(selected['assembly']==arm['native_assembly'],'different default assembly')
    pipeline=read('orders.json')['records']
    for cpu,label in [('apple-m1','m4'),('cortex-a55','a55')]:
        case,=[c for c in pipeline if c['label']==label]
        require(traces[cpu+'-default']['assembly']==case['variants']['stock']['assembly']+['ret'],
                'different lowering for '+label)
    records=selected['selections']
    require(restore(records)==list(range(23)),'schedule was not the identity')
    require([x['node'] for x in records]==[22,21,0,1,2,3,4]+list(range(20,4,-1)),'decision order')
    require(all(x['latency_suppressed'] for x in records),'latency setting')
    other=traces['apple-m1-latency']['selections']
    require(not any(x['latency_suppressed'] for x in other) and restore(other)==restore(records),'control')
    events=[e for p in records for e in p['comparisons']]
    within=[e for e in events if e['event']=='candidate' and e['incoming']!='FirstValid']
    tie=[e for e in events if e['event']=='fallback']
    require((len(tie),len(within))==(95,107),'comparison counts')
    require(any(e['incumbent']==19 and e['incoming']==11 and not e['top'] for e in tie),'missing tie')
    print('10,000,000 orders, both MIR projections, identity pass and 95/107 fallbacks verified')


if __name__=='__main__': check()
