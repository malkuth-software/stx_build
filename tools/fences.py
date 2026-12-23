#!/usr/bin/env python3
"""Run stx-fences over a counted scan and merge the parts.

prepare  sum the recorded block counts of every workload into one file a unit
bounds   compute callee bounds, then repeat so they cross module boundaries
run      study each counted unit, or one shard of them
report   merge finished units into one table

Each unit has its own result file. A finished file is kept, so an interrupted
run continues where it stopped. A new tool or input needs a new directory.
"""
import argparse
from collections import Counter,defaultdict
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shutil
import subprocess
from recursive import profiles

BEFORE='today_accounting_incoming_order'
SAME='release_accounting_incoming_order'
KEPT='release_accounting_todays_best_order'
AFTER='release_accounting_best_order'
LEAST='release_accounting_lower_bound'
BUCKETS=((1,1),(2,2),(3,4),(5,8),(9,16),(17,29),(30,64),(65,128),(129,None))
ORDER=('today','today_peak_frozen','alias_proved','alias_all_may','calls_known','calls_unknown','markers','calls',
       'branches','branches_every_exit','branches_without_copies','branches_valid_loads','registers','alias_calls',
       'alias_calls_branches','abc_registers','abc_all_may','everything','everything_valid_loads')
CHANGES={
    ('load_after_store','compiler'):'nothing to edit: alias analysis already proves the load and the write are apart',
    ('load_after_store','person'):'the load may overlap the earlier write. If it never does, read the value into a local '
        'before the write, or make the separation visible (restrict, distinct types, a by-value member)',
    ('store_after_access','compiler'):'nothing to edit: alias analysis already proves the write is apart',
    ('store_after_access','person'):'the write may overlap an earlier access. If it never does, collect the result in a '
        'local and write it once, or make the separation visible',
    ('known_call_delay','compiler'):'nothing to edit: price the call by its known lower cost and let independent work run beside it',
    ('unknown_call_delay','compiler'):'nothing to edit: stop draining at the call. Its delay stays unknown',
    ('indirect_call_delay','compiler'):'nothing to edit: stop draining at the call. Its target stays unknown',
    ('memory_intrinsic_delay','compiler'):'nothing to edit: stop draining at the copy or fill',
    ('marker','compiler'):'nothing to edit: the marker emits no code and need not order or drain anything',
    ('assumption','compiler'):'nothing to edit: the assumption emits no code and need not wait for its condition',
    ('branch','compiler'):'nothing to edit: start work that is safe to speculate before the branch',
    ('join','compiler'):'nothing to edit: copy the merge block for the hot path, then order across it',
    ('late_test_same_object','person'):'a value is tested before a load from an object the program has already used. '
        'If that member may be read either way, load first and test after',
    ('late_test','person'):'a value is tested before a load that could have started earlier. If the address is always '
        'valid, load first and test after',
    ('repeated_load','compiler'):'nothing to edit: the second load returns a value the program already has',
    ('repeated_load','person'):'the value is loaded again because something between may have written it. If it cannot '
        'change, read it once into a local',
}
EFFECT=('the call may touch this memory. If it does not, read the values it is held against into locals before the call, '
        'or declare what the callee reads and writes')


def busy(name):
    return bool(name) and subprocess.run(['pgrep','-x',name],stdout=subprocess.DEVNULL).returncode==0


def check(args,out):
    if busy(args.yield_to): raise RuntimeError('stopped: '+args.yield_to+' is running')
    if shutil.disk_usage(out).free<args.free<<30: raise RuntimeError('stopped: too little free space')


def units(scan):
    found={}
    for line in (scan/'index.ndjson').read_text().splitlines():
        name=Path(json.loads(line)['facts'])
        found[int(name.stem)]=name
    return found


def prepare(args):
    names=units(args.scan)
    counts=profiles(sorted(args.profiles.glob('*.txt')),args.scan,names,args.accept_unversioned)
    folder=args.output/'counts'
    folder.mkdir(parents=True)
    total=0
    for unit,blocks in sorted(counts.items()):
        rows=[(f,b,sum(samples)) for (f,b),samples in sorted(blocks.items())]
        total+=sum(row[2] for row in rows)
        if rows: (folder/f'{unit:05}').write_text(''.join('%d %d %d\n'%row for row in rows))
    print('block visits',total)


def each(args,items,work):
    def guarded(item):
        check(args,args.output)
        return work(item)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for number,result in enumerate(pool.map(guarded,items),1):
            if number%50==0 or number==len(items): print(number,'of',len(items),flush=True)
            yield result


def tool(args,*words):
    command=['nice','-n','10',args.tool,*words,'--arch',args.arch]
    done=subprocess.run(command,capture_output=True,text=True,timeout=3600)
    if done.returncode: raise RuntimeError(f'{Path(words[0]).name}: {done.stderr.strip()[-400:]}')
    return done.stdout


def bounds(args):
    names=units(args.scan)
    for step in range(args.rounds):
        dest=args.output/f'bounds.{step}'
        if dest.exists(): continue
        extra=['--callees',args.output/f'bounds.{step-1}'] if step else []
        def one(unit,extra=extra): return tool(args,args.scan/names[unit].with_suffix('.bc'),'--bounds',*extra)
        table={}
        for text in each(args,sorted(names),one):
            for line in text.splitlines():
                name,*numbers=line.split(' ')
                row=list(map(int,numbers))
                old=table.setdefault(name,row)
                # Definitions can differ between units. Keep what all allow.
                top=max(old[3],row[3]) if old[3] and row[3] else 0
                table[name]=[min(a,b) for a,b in zip(old[:3],row)]+[top]
        dest.write_text(''.join(f'{name} '+' '.join(map(str,row))+'\n' for name,row in sorted(table.items())))
        print('round',step,'callees',len(table),'lower ticks',sum(row[0] for row in table.values()),flush=True)


def run(args):
    names=units(args.scan)
    counts=args.output/'counts'
    parts=args.output/'parts'
    parts.mkdir(exist_ok=True)
    table=args.output/f'bounds.{args.rounds-1}'
    if not table.is_file(): raise ValueError('run bounds first')
    shard,total=map(int,args.shard.split('/'))
    chosen=[int(p.name) for k,p in enumerate(sorted(counts.iterdir())) if k%total==shard]
    waiting=[unit for unit in chosen if not (parts/f'{unit:05}.json').exists()]
    def one(unit):
        try: text=tool(args,args.scan/names[unit].with_suffix('.bc'),counts/f'{unit:05}','--callees',table)
        except (RuntimeError,subprocess.SubprocessError) as error: return f'{unit}: {error}'
        part=parts/f'{unit:05}.partial'
        part.write_text(text)
        part.replace(parts/f'{unit:05}.json')
        return None
    failures=[error for error in each(args,waiting,one) if error]
    for error in failures: print('FAILED',error)
    if failures: raise SystemExit(1)


def merge(folder):
    releases={}
    fences={}
    sums=Counter()
    published=[0,0]
    finished=sorted(folder.glob('*.json'))
    for path in finished:
        part=json.loads(path.read_text())
        published=[a+b for a,b in zip(published,part['published_model'])]
        sums.update({k:v for k,v in part.items() if isinstance(v,int)})
        for name,row in part['releases'].items():
            into=releases.setdefault(name,dict(ceiling=row['ceiling'],ticks=Counter(),sizes=Counter(),ends=Counter(),
                                               bounds=defaultdict(lambda:[0,0])))
            into['ticks'].update({k:v for k,v in row.items() if isinstance(v,int) and k!='ceiling'})
            for size,weight in row['window_sizes']: into['sizes'][size]+=weight
            into['ends'].update(row['window_ends'])
            for name_,(visits,ticks) in row['upper_bounds'].items():
                into['bounds'][name_][0]+=visits
                into['bounds'][name_][1]+=ticks
        for row in part['fences']:
            old=fences.setdefault(row['key'],dict(visits=0,saving=0,accounting=0,strongest=0,function='',detail='',units=0))
            for key in ('visits','saving','accounting'): old[key]+=row[key]
            old['units']+=1
            if row['strongest']>old['strongest']:
                old.update(strongest=row['strongest'],function=row['function'],detail=row['detail'])
    return releases,fences,sums,published,len(finished)


def quantile(sizes,part,by_size):
    entries=[(size,weight*(size if by_size else 1)) for size,weight in sorted(sizes.items())]
    goal=part*sum(weight for _,weight in entries)
    seen=0
    for size,weight in entries:
        seen+=weight
        if seen>=goal: return size
    return 0


def source(path):
    if path.startswith('~'): return 'near '+source(path[1:])
    match=re.search(r'(?:^|/)((?:clang|llvm|c\+\+)/.*)$',path)
    while match and re.search(r'/(?:clang|llvm)/(?:include|lib|tools)/',match[1]):
        shorter=re.search(r'/((?:clang|llvm)/(?:include|lib|tools)/.*)$',match[1])
        if not shorter: break
        match=shorter
    return match[1] if match else path.split('/')[-1]


def fence_rows(fences):
    rows=[]
    for key,row in fences.items():
        kind,who,basis,file,line,column,other,partner=key.split('\t')
        change=CHANGES.get((kind,who))
        if change is None:
            change=EFFECT if who=='person' else 'nothing to edit: alias analysis proves the call does not touch this memory'
        rows.append(dict(kind=kind,who=who,basis=basis,place=f'{source(file)}:{line}:{column}' if file else 'no line recorded',
                         against=f'{source(other)}:{partner}' if other else '',change=change,**row))
    return sorted(rows,key=lambda row:(-row['saving'],row['place'],row['kind'],row['who'],row['against']))


def report(args):
    found,fences,sums,published,parts=merge(args.output/'parts')
    releases={name:found.pop(name) for name in ORDER if name in found}
    if found: raise ValueError('unknown release '+', '.join(found))
    wanted=len(list((args.output/'counts').iterdir()))
    base=releases['today']['ticks'][BEFORE]
    lines=[f'units {parts} of {wanted}, block visits {releases["today"]["ticks"]["visits"]}',
           f'published model: {published[0]} before, {published[1]} after, {100*(1-published[1]/published[0]):.3f}%','',
           'Percentages are of the incoming order under today\'s accounting. The first two columns are',
           'different things and must not be added: ACCOUNTING is a cheaper rule for the same order,',
           'ORDERING is a better order under one rule. A ceiling assumes what nobody proved.','',
           f'{"release":<24}{"ACCOUNTING":>11}{"ORDERING":>10}{"of which":>10}{"of which":>10}{"most any":>10}{"proved":>9}{"visits":>9}',
           f'{"":<24}{"same order":>11}{"same rule":>10}{"today has":>10}{"is new":>10}{"order can":>10}{"optimal":>9}{"changed":>9}']
    for name,row in releases.items():
        t=row['ticks']
        if t[BEFORE]!=base: raise ValueError(name+' does not cover the same work')
        cells=[100*(base-t[SAME])/base,100*(t[SAME]-t[AFTER])/base,100*(t[SAME]-t[KEPT])/base,100*(t[KEPT]-t[AFTER])/base,
               100*(t[SAME]-t[LEAST])/base,100*t['ticks_proved_optimal']/t[AFTER],100*t['visits_reordered']/t['visits']]
        lines.append(f'{name:<24}{cells[0]:>10.2f}%{cells[1]:>9.2f}%{cells[2]:>9.2f}%{cells[3]:>9.2f}%'
                     f'{cells[4]:>9.2f}%{cells[5]:>8.1f}%{cells[6]:>8.1f}%'+('  ceiling' if row['ceiling'] else ''))
    lines+=['','weighted ticks',f'{"release":<24}'+''.join(f'{k:>20}' for k in ('today,incoming','release,incoming','release,best','lower bound'))]
    for name,row in releases.items():
        lines.append(f'{name:<24}'+''.join(f'{row["ticks"][k]:>20}' for k in (BEFORE,SAME,AFTER,LEAST)))
    lines+=['','window sizes in operations, weighted by executions',
            f'{"release":<24}{"windows":>16}{"mean":>7}{"p50":>5}{"p90":>5}{"p99":>5}{"max":>6}  the median operation sits in a window of']
    for name,row in releases.items():
        sizes=row['sizes']
        count=sum(sizes.values())
        work=sum(size*weight for size,weight in sizes.items())
        lines.append(f'{name:<24}{count:>16}{work/count:>7.2f}'+''.join(f'{quantile(sizes,p,False):>5}' for p in (.5,.9,.99))+
                     f'{max(sizes):>6}  {quantile(sizes,.5,True)}')
    labels=[f'{a}' if a==b else f'{a}+' if b is None else f'{a}-{b}' for a,b in BUCKETS]
    lines+=['','share of windows by size, percent',f'{"release":<24}'+''.join(f'{label:>8}' for label in labels)]
    for name,row in releases.items():
        count=sum(row['sizes'].values())
        shares=[sum(w for s,w in row['sizes'].items() if s>=a and (b is None or s<=b)) for a,b in BUCKETS]
        lines.append(f'{name:<24}'+''.join(f'{100*share/count:>8.2f}' for share in shares))
    lines+=['','what ends a window, percent of executed ends']
    for name in ('today','calls','branches','alias_calls_branches'):
        ends=releases[name]['ends']
        total=sum(ends.values())
        lines.append(f'{name:<24}'+', '.join(f'{k} {100*v/total:.1f}' for k,v in sorted(ends.items(),key=lambda e:(-e[1],e[0]))))
    lines+=['','upper cost of a block visit, percent of visits / percent of ticks (the lower cost is always known)']
    for name in ('today','calls'):
        bounds_=releases[name]['bounds']
        visits=sum(v for v,_ in bounds_.values())
        ticks=sum(t for _,t in bounds_.values())
        lines.append(f'{name:<24}'+', '.join(f'{k} {100*v/visits:.1f}/{100*t/ticks:.1f}' for k,(v,t) in sorted(bounds_.items())))
    lines+=['',*(f'{key}: {value}' for key,value in sorted(sums.items()))]
    lines.append('visits_without_alias_answers: '+str(releases['alias_proved']['ticks']['visits_without_alias_answers']))
    rows=fence_rows(fences)
    groups=defaultdict(Counter)
    for row in rows: groups[row['kind'],row['who'],row['basis']].update(saving=row['saving'],count=1)
    lines+=['','fences by kind. One fence released at a time, so savings overlap and do not sum to a release.']
    for (kind,who,basis),row in sorted(groups.items(),key=lambda e:(-e[1]['saving'],e[0])):
        lines.append(f'{kind:<26}{who:<10}{basis:<7}{row["count"]:>8} places {100*row["saving"]/base:>7.3f}%')
    for title,keep in (('all',lambda row:True),('a person can clear',lambda row:row['who']=='person')):
        lines+=['',f'top {args.top} fences, {title}. ticks recoverable, share, executions']
        for number,row in enumerate([row for row in rows if keep(row)][:args.top],1):
            lines.append(f'{number:>3} {row["saving"]:>13} {100*row["saving"]/base:>7.3f}% {row["visits"]:>12} {row["kind"]} '
                         f'[{row["who"]}, {row["basis"]}] {row["place"]}'+(f' against {row["against"]}' if row['against'] else ''))
            lines.append(f'      in {row["function"]}'+(f' ({row["detail"]})' if row['detail'] else ''))
            lines.append('      '+row['change'])
    text='\n'.join(lines)+'\n'
    (args.output/'report.txt').write_text(text)
    (args.output/'ranked.json').write_text(json.dumps(rows[:args.keep],indent=1)+'\n')
    print(text)


def main():
    parser=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('step',choices=['prepare','bounds','run','report'])
    parser.add_argument('output',type=Path)
    parser.add_argument('--scan',type=Path)
    parser.add_argument('--profiles',type=Path)
    parser.add_argument('--tool',default='stx-fences')
    parser.add_argument('--arch',choices=['arm64','x86_64'],default='arm64')
    parser.add_argument('--jobs',type=int,choices=range(1,5),default=1)
    parser.add_argument('--rounds',type=int,choices=range(1,9),default=3)
    parser.add_argument('--shard',default='0/1',help='K/N, the Kth of N independent parts')
    parser.add_argument('--yield-to',help='stop if a process of this exact name is running')
    parser.add_argument('--free',type=int,default=8,help='stop below this many GiB free')
    parser.add_argument('--top',type=int,default=20)
    parser.add_argument('--keep',type=int,default=2000)
    parser.add_argument('--accept-unversioned',action='store_true')
    args=parser.parse_args()
    if args.step!='report' and args.scan is None: parser.error('--scan is required')
    if args.step=='prepare' and args.profiles is None: parser.error('--profiles is required')
    if args.step!='prepare' and not args.output.is_dir(): parser.error('missing output directory')
    try: dict(prepare=prepare,bounds=bounds,run=run,report=report)[args.step](args)
    except (OSError,ValueError,RuntimeError,subprocess.SubprocessError) as error: parser.exit(1,f'{error}\n')


if __name__=='__main__': main()
