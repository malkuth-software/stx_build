"""Match private Instruments samples to completed, measured compiler PIDs."""
from pathlib import Path
import json,sys
from collections import Counter
from rounds import require,write

def summarize(rows):
    if not rows:return None
    exposure=sum(r['ns'] for r in rows)
    weighted=[sum(rec['weighted'][i] for rec in rows) for i in range(4)]
    scale=sum(weighted)
    require(scale>0 and exposure>0,'no measured bandwidth')
    return dict(samples=sum(r['samples'] for r in rows),processes=len(set(r['pid'] for r in rows)),
                thread_ns=exposure,weighted=weighted,shares_pct=[round(100*x/scale,5) for x in weighted])


def run(root):
    jobs=json.loads((root/'processes.json').read_bytes())
    pid={}
    for version,records in jobs.items():
        for name,item in records.items():
            require(item['pid'] not in pid,'PID reuse')
            pid[item['pid']]=(version,name)
    windows=[json.loads(row) for row in (root/'windows.jsonl').read_text().splitlines()]
    sets=[]
    all_records=[]
    reasons=Counter()
    for win in windows:
        kept=[]
        for rec in win.get('records',[]):
            if rec['pid'] not in pid:continue
            version,job=pid[rec['pid']]
            require(rec['label']==version,'cross attribution')
            kept.append(rec)
        if len(set(r['label'] for r in kept))!=2:
            reasons[win.get('error','no simultaneous observations')]+=1
            continue
        sets.append(dict(start=win['start'],end=win['end'],**{
          mode:summarize([r for r in kept if r['label']==mode]) for mode in jobs}))
        all_records.extend(kept)
    summary={}
    for mode in jobs:
        rec=[r for r in all_records if r['label']==mode]
        summary[mode]=dict(all=summarize(rec),performance=summarize([r for r in rec if 'P Core' in r['core']]),
                           efficiency=summarize([r for r in rec if 'E Core' in r['core']]))
    print(len(sets),reasons,summary)
    write(root/'bottlenecks.json',dict(included=len(sets),excluded=reasons,by_build=summary,windows=sets))


if __name__=='__main__':
    run(Path(sys.argv[1]))
