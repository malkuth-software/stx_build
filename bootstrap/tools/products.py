"""Compare every output from the three completed Ninja graphs.

Paths are private. Only names of the three principal products and totals
by kind leave the build root. All byte comparisons use the raw files.
"""
import argparse
from collections import Counter
from datetime import datetime
import hashlib
import json
from pathlib import Path
import os
from rounds import digest,require,write,stamp


def category(name):
    if name.startswith('bin/'): return 'tools'
    suffix=Path(name).suffix
    return {'.o':'object','.a':'library','.pch':'precompiled_header',
            '.h':'header','.inc':'include','.modulemap':'module_map',
            '.tcc':'template','.json':'json'}.get(suffix,'other')


def inventory(work,where):
    tree=where/'tree'
    original=work/'tree'
    logs=(tree/'.ninja_log').read_text().splitlines()[1:]
    files={}
    for line in logs:
        path=Path(line.split('\t')[3])
        if path.is_absolute():
            path=path.relative_to(original)
        require('..' not in path.parts,'external Ninja product')
        name=path.as_posix()
        if name in files: continue
        product=tree/path
        if product.is_symlink():
            target=os.readlink(product)
            files[name]=dict(kind='symlink',link=target)
        elif product.is_file():
            files[name]=dict(kind='file',bytes=product.stat().st_size,sha256=digest(product))
        else:
            files[name]=dict(kind='missing')
    missing=[p for p in files if files[p]['kind']=='missing']
    manifest=json.dumps(files,sort_keys=True,separators=(',',':')).encode()
    write(where/'inventory.json',files)
    return files,dict(entries=len(files),aliases=len(logs)-len(files),missing=len(missing),
                      sha256=hashlib.sha256(manifest).hexdigest())


def compare(before,after,output):
    equal=Counter()
    different=Counter()
    matched=Counter()
    failures=[]
    for name in sorted(set(before)|set(after)):
        key=category(name)
        matched[key]+=1
        if before.get(name)==after.get(name) and before[name]['kind']!='missing':
            equal[key]+=1
        else:
            different[key]+=1
            failures.append(name)
    write(output,failures)
    return dict(total=sum(matched.values()),identical=sum(equal.values()),different=len(failures),
                compared_by_type=matched,identical_by_type=equal,different_by_type=different,
                principal={k:bool('bin/'+k in before and before.get('bin/'+k)==after.get('bin/'+k))
                           for k in ('clang-23','llc','lld')})


def accumulate(totals,record):
    for k,v in record.items():
        if isinstance(v,dict):
            accumulate(totals.setdefault(k,{}),v)
        elif k.endswith('_depth'):
            totals[k]=max(totals.get(k,0),v)
        else:
            totals[k]=totals.get(k,0)+v


def counters(folder):
    totals={}
    coverage=Counter()
    for filename in sorted(folder.glob('unit-*.json')):
        data=json.loads(filename.read_bytes())
        accumulate(totals,data)
        coverage['records']+=1
        coverage['with_functions']+=int(data['functions']>0)
        coverage['with_nested_calls']+=int(data['external_calls']+data['nested_calls']>0)
        coverage['with_reshaped_child']+=int(data['shaped_children']>0)
        coverage['with_macro_moves']+=int(data['macro']['across_calls']>0)
        coverage['with_sinking']+=int(data['sink']['operations']>0)
        coverage['with_stall_moves']+=int(data['stall']['changed']>0)
        coverage['with_machine_picks']+=int(data['issued']>0)
        coverage['with_all_levels']=coverage['with_all_levels']+int(
            data['macro']['across_calls']>0 and data['stall']['changed']>0 and data['departures']>0)
    require(totals['modules']==coverage['records'],'incomplete module records')
    require(totals['machine_nodes']==totals['issued'],'unaccounted picks')
    require(totals['external_calls']>0 and totals['nested_calls']>0 and totals['shaped_children']>0,
            'missing hierarchy')
    require(totals['macro']['across_calls'] and totals['stall']['changed'] and
            totals['guided_decisions'] and totals['departures'],'missing scheduling level')
    return dict(coverage=coverage,counts=totals)


def ratio(first,other):
    return round(100*(other/first-1),6)


def same_file(x,y):
    if x.is_symlink() or y.is_symlink():
        return x.is_symlink() and y.is_symlink() and os.readlink(x)==os.readlink(y)
    if not x.is_file() or not y.is_file(): return False
    if x.stat().st_size!=y.stat().st_size: return False
    with x.open('rb') as left,y.open('rb') as right:
        while True:
            a=left.read(1024*1024)
            b=right.read(1024*1024)
            if a!=b: return False
            if not a: return True


def binary_directory(x,y):
    a=x/'bin'
    b=y/'bin'
    names={p.name for p in a.iterdir()}|{p.name for p in b.iterdir()}
    return {name:same_file(a/name,b/name) for name in sorted(names)}


def compare_bytes(before,after,files,result):
    # A second direct, chunked comparison independent of the digest check.
    counts=Counter()
    for name in sorted(files):
        kind=category(name)
        counts[kind]+=int(same_file(before/name,after/name))
    for kind,n in counts.items():
        require(n==result['identical_by_type'].get(kind,0),'file mismatch after hashing '+kind)
    result['direct_identical_by_type']=counts
    result['bin_directory']=binary_directory(before,after)


def monitoring(root,stage,run):
    path=root/f'watch{stage}.jsonl'
    samples=[json.loads(line) for line in path.read_text().splitlines()]
    start=datetime.fromisoformat(run['start']).timestamp()
    end=datetime.fromisoformat(run['end']).timestamp()
    timed=[s for s in samples if start<=datetime.fromisoformat(s['local']).timestamp()<=end]
    stamps=[start]+[datetime.fromisoformat(s['local']).timestamp() for s in timed]+[end]
    return dict(round=stage,interval_seconds=10,samples=timed,
                longest_gap_seconds=max(b-a for a,b in zip(stamps,stamps[1:])),
                external_seen=sum(s.get('other_processes',0)>0 for s in timed),
                own_seen=sum(s.get('our_processes',0)>0 for s in timed),
                unavailable=sum('unavailable' in s for s in timed))


def report(a):
    root=a.work.resolve(strict=True)
    output=a.out
    output.mkdir(parents=True,exist_ok=False)
    builds=[root/f'round-{i}' for i in range(1,4)]
    times=[json.loads((p/'run.json').read_text()) for p in builds]
    index=json.loads((root/'feedback/summary.json').read_text())
    for i,rec in enumerate(times):
        require(rec['stage']==i+1 and rec['status']==0,'unfinished build')
        for key in ('version','jobs','targets','options','commands','commands_sha256','object_count','source_date_epoch'):
            require(times[0][key]==rec[key],'conditions differ: '+key)
        require(digest(builds[i]/'tree/compile_commands.json')==rec['commands_sha256'],'commands changed')
    require(times[2]['driver_sha256']==times[1]['products']['clang-23'],'wrong compiler')
    require(times[0]['driver_sha256']!=times[1]['driver_sha256'],'stock compiler twice')
    require(times[0]['object_count']==index['objects'],'incomplete index')
    require(digest(root/'feedback/index.bin')==index['index_sha256'],'feedback changed')
    data=counters(builds[1]/'counters')
    manifests=[]
    for where,timing in zip(builds,times,strict=True):
        files,summary=inventory(root,where)
        for name,key in timing['products'].items():
            require(files['bin/'+name]['sha256']==key,'altered product')
        timing['inventory']=summary
        manifests.append(files)
    first,middle,last=manifests
    equivalence=compare(first,last,root/'first-last-differences.json')
    compare_bytes(builds[0]/'tree',builds[2]/'tree',set(first)|set(last),equivalence)
    changed=compare(first,middle,root/'first-middle-differences.json')
    require(not changed['principal']['clang-23'],'compiler did not change')
    original=times[0]
    history=root/'previous-pair'
    if history.is_dir():
        # The new matched pair was built in reverse order. Feedback and
        # the secondary timing belong to the old control, not the repeat.
        origin=history/'round-1'
        original=json.loads((origin/'run.json').read_bytes())
        for key in ('driver_sha256','commands_sha256','jobs','targets','object_count','options'):
            require(original[key]==times[0][key],'stock identity changed: '+key)
        require(original['end']<=times[1]['start']<times[1]['end']<=times[2]['start'] and
                times[2]['end']<=times[0]['start'],'unexpected order')
        prior,past=inventory(root,origin)
        original['inventory']=past
        repeated=compare(prior,first,root/'stock-repeat-differences.json')
        seed_products=compare(prior,middle,root/'original-middle-differences.json')
        interrupted=json.loads((history/'interrupted-third/round-3/stop.json').read_bytes())
        require(interrupted['status']!=0,'interrupted status')
        series=[monitoring(root,stage,times[stage-1]) for stage in (3,1)]
        write(output/'pair.json',dict(order=[3,1],original_stock=original,
              original_to_repeat=repeated,original_to_middle=seed_products,
              excluded_attempt=dict(status=interrupted['status'],start=interrupted['start'],
                                    end=interrupted['end']),monitoring=series))
    t1,t2,t3=[r['ninja_ns'] for r in times]
    reference=original['ninja_ns']
    extra=index['elapsed_ns']
    delta=dict(last_minus_first_ns=t3-t1,last_time_pct=ratio(t1,t3),
               optimizing_ninja_pct=ratio(reference,t2),optimizing_with_feedback_ns=t2+extra,
               optimizing_with_feedback_pct=ratio(reference,t2+extra),
               last_object_work_pct=ratio(times[0]['object_work_ms'],times[2]['object_work_ms']))
    cpu=[r['children_user_s']+r['children_system_s'] for r in times]
    delta.update(ninja_children_cpu_seconds=cpu,last_cpu_pct=ratio(cpu[0],cpu[2]),
                 optimizing_cpu_pct=ratio(original['children_user_s']+original['children_system_s'],cpu[1]))
    combined=[r['ninja_ns']+r['configure_ns'] for r in times]
    combined[1]+=extra
    delta.update(with_configuration_and_index_ns=combined,
                 last_time_with_configuration_pct=ratio(combined[0],combined[2]),
                 optimizing_time_with_configuration_pct=ratio(reference+original['configure_ns'],combined[1]),
                 optimizing_reference_ninja_ns=reference)
    write(output/'builds.json',dict(rounds=times,change=delta))
    write(output/'equivalence.json',dict(first_to_last=equivalence,first_to_middle=changed))
    write(output/'feedback.json',index)
    write(output/'decisions.json',data)
    print(stamp(),json.dumps(delta),flush=True)
    print('first to last',equivalence,flush=True)
    print('first to middle',changed,flush=True)
    print('coverage',data['coverage'],flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('work',type=Path)
    p.add_argument('out',type=Path)
    report(p.parse_args())
