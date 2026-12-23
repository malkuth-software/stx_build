"""Offline selection and replay, bound to a private matching compiler and input.

No instruction order crosses this boundary. The outer analysis nominates
regions by bit and the compiler makes a fresh live scheduling decision.
An artifact qualifies for the report only after an exact order audit.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import subprocess

from audit import same_input,compare
from collect import check,object_info,sources
from corpus import cg,env,digest
from survey import stream,robust,improve,record
from reload import detail


def nominate(arch,b,t):
    if not same_input(b,t) or b['status']!='priced' or b['actual']==t['actual']:
        return False
    check(b['screen']==t['screen']=='accepted','unattributed change')
    d=compare(arch,b,b['actual'],t['actual'])
    good='skip' not in d and robust(d) and improve(d)
    return good


def run(probe,job,root,work,bits,mode):
    obj=work/'result.o'
    path=work/'trace.log'
    e=env(mode,job['arch'])
    e['STX_REGIONS']=bits
    with path.open('wb') as log:
        p=subprocess.run(cg(probe,job,root,obj),env=e,stderr=log,timeout=600)
    check(p.returncode==0,'machine verifier failed')
    result=object_info(obj)
    if mode=='statistics':
        counts=[0,0,0]
        with path.open() as lines:
            for line in lines:
                check(line.startswith('REUSE '),'unexpected statistics')
                current=[int(x) for x in line.split()[1:]]
                check(len(current)==3 and current[0]==counts[0]+1 and current[1]+current[2]<=current[0],
                      'inconsistent table counters')
                counts=current
        result['queries'],result['hits'],result['evictions']=counts
    elif mode!='review': check(path.stat().st_size==0,'unexpected diagnostics')
    return result


def verify(work,capture,stem,arch,bits):
    metrics=Counter()
    base=stream(capture,stem,'detail')
    trial=stream(capture,stem,'trial')
    final=detail(work/'trace.log')
    for i,(b,t,f,bit) in enumerate(zip(base,trial,final,bits,strict=True),1):
        check(i==b['id']==f['id'] and same_input(b,f),'projection changed')
        if b['status']!='priced':
            check(bit=='0','unexpected selection')
            continue
        check(f['candidate']==b['candidate'],'proposal changed')
        if bit=='0':
            check(b['actual']==f['actual'],'unselected movement')
            continue
        check(t['actual']==f['actual'] and b['actual']!=f['actual'],'selected movement differs')
        score=compare(arch,b,b['actual'],f['actual'])
        check('skip' not in score and robust(score) and improve(score),'adverse movement')
        record(metrics,score)
    return metrics


def evaluate(a):
    working=a.out
    working.mkdir(parents=True,exist_ok=a.resume)
    index=sources(a.corpus)
    setup=working/'setup.json'
    identity=dict(probe=digest(a.probe),reference=json.loads((a.capture/'setup.json').read_bytes()))
    if setup.exists(): check(json.loads(setup.read_bytes())==identity,'changed compiler')
    setup.write_text(json.dumps(identity))
    totals={}
    for job in index:
        stem=job['file'][:-3]
        record_file=working/(stem+'.json')
        arch=job['arch']
        if record_file.exists():
            item=json.loads(record_file.read_bytes())
            check(item['input']==job,'input changed')
        else:
            source=json.loads((a.capture/(stem+'.json')).read_bytes())
            check(source['input']==job,'input changed')
            base=stream(a.capture,stem,'detail')
            trial=stream(a.capture,stem,'trial')
            bits=''.join('1' if nominate(arch,b,t) else '0' for b,t in zip(base,trial,strict=True))
            check(len(bits)==source['detail']['regions']<=65536,'unsupported translation unit')
            review=run(a.probe,job,a.corpus,working,bits,'review')
            summary=verify(working,a.capture,stem,arch,bits)
            check(summary['compared']==bits.count('1'),'wrong selected count')
            selected=run(a.probe,job,a.corpus,working,bits,'selected')
            check(review==selected,'quiet replay differs')
            deferred=run(a.probe,job,a.corpus,working,'','defer')
            check(deferred['object_sha']==source['trial']['object_sha'],'lazy dispatch differs')
            cached=run(a.probe,job,a.corpus,working,'','statistics')
            check(cached['object_sha']==deferred['object_sha'],'memoized dispatch differs')
            if job['file'].startswith('00-'):
                for malformed in ('',bits+'x','0'*len(bits)):
                    empty=run(a.probe,job,a.corpus,working,malformed,'selected')
                    check(empty['object_sha']==source['stock']['object_sha'],'invalid mask not inert')
            item=dict(input=job,mask=bits,metrics=summary,selected=selected,defer=deferred,memo=cached,
                      stock_instructions=source['stock']['instructions'])
            record_file.write_text(json.dumps(item,indent=2)+'\n')
        values=totals.setdefault(arch,Counter())
        values.update(item['metrics'])
        values['units']+=1
        values['regions']+=len(item['mask'])
        values['stock_disassembled']+=item['stock_instructions']
        values['selected_disassembled']+=item['selected']['instructions']
        values['deferred_disassembled']+=item['defer']['instructions']
        for key in ('queries','hits','evictions'):
            values[key]+=item['memo'][key]
        print(stem,item['mask'].count('1'),len(item['mask']),flush=True)
    (working/'selection.json').write_text(json.dumps(totals,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('probe','corpus','capture','out'):
        p.add_argument(key,type=Path)
    p.add_argument('--resume',action='store_true')
    evaluate(p.parse_args())
