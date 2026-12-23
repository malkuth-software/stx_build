"""Collapse measured call cycles and propagate exclusive costs to their callers."""
from collections import Counter,defaultdict,deque
import heapq
import json
import math
from .repetition import components


def condense(entries,exclusive,edges):
    """Compute per-invocation costs given entries and a direct-call model.

    Each component is counted once for a call crossing its boundary.
    Calls within an SCC are already included in the measured executions.
    Missing source contexts are roots. No inferred branch frequency is used.
    """
    if entries.keys()!=exclusive.keys() or any(v<0 for v in entries.values()):
        raise ValueError('unexpected entry counts')
    incoming=Counter()
    for (a,b),weight in edges.items():
        if a not in entries or b not in entries or weight<0: raise ValueError('bad binding')
        incoming[b]+=weight
    excess={b for b in incoming if incoming[b]>entries[b]}
    # Contradictory caller counts are not evidence of a binding.
    use={(a,b):w for (a,b),w in edges.items() if b not in excess and w}
    adj={i:[] for i in entries}
    for a,b in use: adj[a].append(b)
    cycles=list(components(adj))
    owner={v:min(c) for c in cycles for v in c}
    members=defaultdict(list)
    for key in entries:
        owner.setdefault(key,key)
        members[owner[key]].append(key)
    child=defaultdict(Counter)
    parents=defaultdict(set)
    count=Counter()
    arrivals=Counter()
    for item,n in entries.items(): count[owner[item]]+=n
    for (a,b),w in use.items():
        i,j=owner[a],owner[b]
        if i==j:
            count[i]-=w
        else:
            child[i][j]+=w
            arrivals[j]+=w
            parents[j].add(i)
    outgoing={k:len(child[k]) for k in members}
    ready=deque(k for k in members if outgoing[k]==0)
    result={}
    roots=[[],[]]
    no_entry=0
    while ready:
        k=ready.popleft()
        if count[k]<arrivals[k]: raise ValueError('entry underflow')
        local=[sum(exclusive[x][i] for x in members[k]) for i in (0,1)]
        total=[]
        for i in (0,1):
            rest=math.fsum(m*result[u]['charge'][i] for u,m in child[k].items())
            total.append(local[i]+rest)
        if count[k]:
            charge=[v/count[k] for v in total]
            for i in (0,1): roots[i].append((count[k]-arrivals[k])*charge[i])
        else:
            # An observed block with no attributable entry stays in the
            # exclusive ledger and cannot be priced for a caller.
            charge=None
            no_entry+=1
            for i in (0,1): roots[i].append(total[i])
        depth=max((result[j]['depth'] for j in child[k]),default=0)+1
        result[k]=dict(members=members[k],entries=count[k],charge=charge,local=local,
                       total=total,depth=depth,unattributed=count[k]-arrivals[k])
        for p in parents[k]:
            outgoing[p]-=1
            if not outgoing[p]: ready.append(p)
    if len(result)!=len(members): raise ValueError('uncondensed component')
    check=[math.fsum(group) for group in roots]
    exact=[sum(cost[i] for cost in exclusive.values()) for i in (0,1)]
    if any(not math.isclose(x,y,rel_tol=1e-12,abs_tol=1e-6) for x,y in zip(check,exact)):
        raise ValueError('exclusive totals and boundary prices disagree')
    stats=dict(observed_functions=len(entries),components=len(members),recursive_components=len(cycles),
               recursive_members=sum(map(len,cycles)),largest_cycle=max(map(len,cycles),default=0),
               depth=max((x['depth'] for x in result.values()),default=0),
               matched_edges=len(use),matched_calls=sum(use.values()),inconsistent=len(excess),
               excluded_calls=sum(incoming[t] for t in excess),without_entries=no_entry,
               exclusive=exact,expanded=check)
    return result,owner,stats


def observations(path):
    with path.open(encoding='utf8') as stream:
        for line in stream:
            yield json.loads(line)


def repeated(path,entries,limit):
    """Count block visits beyond one visit per invocation, per sample.

    An invocation that did not reach the block makes the bound looser.
    Ignore a sample if the function has no attributable entry counter.
    Never multiply a function's inclusive price by a loop count.
    """
    leaders=[]
    for ordinal,row in enumerate(observations(path)):
        if not row['block']: continue
        node=(row['unit'],row['function'])
        count=0
        visits=0
        excess=0
        for i,hits in enumerate(row['samples']):
            entry=entries[i].get(node,0)
            if entry:
                count+=entry
                visits+=hits
                excess+=max(0,hits-entry)
        work=excess*row['own_before']
        if not work or (len(leaders)==limit and leaders[0][0]>=work): continue
        source=next((loc for loc in row['locations'] if loc[1]),None)
        item=dict(unit=node[0],function=node[1],symbol=row['symbol'],label=row['label'],
                  location=source,entries=count,visits=visits,repeated_at_least=excess,
                  repeated_work=work,own_before=row['own_before'],visits_per_entry=visits/count)
        entry=(work,-ordinal,item)
        if len(leaders)<limit: heapq.heappush(leaders,entry)
        else: heapq.heapreplace(leaders,entry)
    return [item for _,_,item in sorted(leaders,reverse=True)]


def witness(row):
    """Use original IR identities, including for new neighbours of a moved call."""
    order=row['order']
    kinds=row['ops']
    sites=row['locations']
    targets=row['call_sites']
    def site(pos):
        if pos<0 or pos>=len(order): return None
        k=order[pos]
        if k>=len(kinds): return None
        return dict(id=k,op=kinds[k],location=sites[k])
    changes=[]
    calls=[]
    for j,i in enumerate(order):
        if i==j or i>=len(kinds): continue
        if len(changes)<24:
            changes.append(dict(original=i,selected=j,op=kinds[i],location=sites[i]))
        if kinds[i] in ('call','invoke','callbr') and len(calls)<12:
            calls.append(dict(original=i,selected=j,target=targets.get(str(i)),location=sites[i],
                              previous=site(j-1),following=site(j+1)))
    return dict(label=row['label'],value=row['macro_saving'],hits=row['hits'],
                locations=[p for p in sites if p[1]][:4],changed=changes,moved_calls=calls,
                elapsed=[row[k] for k in ('inherited','micro','groups','after')],
                opaque=row['opaque'],peak=[row['peak_before'],row['peak_after']],
                semantic_permission=False)


def collect(path,count):
    seen={}
    symbols=defaultdict(list)
    entries=[Counter() for _ in range(count)]
    edges=[Counter() for _ in range(count)]
    local=[defaultdict(Counter) for _ in range(count)]
    sites={}
    weights=defaultdict(Counter)
    for row in observations(path):
        node=(row['unit'],row['function'])
        name=row['symbol']
        if node not in seen:
            symbols[name].append(node)
            seen[node]=name
        elif name!=seen[node]: raise ValueError('symbol changed within profile')
        if len(row['samples'])!=count: raise ValueError('wrong input population')
        for k,n in enumerate(row['samples']):
            if not n: continue
            entries[k].setdefault(node,0)
            if not row['block']: entries[k][node]+=n
            local[k][node][0]+=n*row['own_before']
            local[k][node][1]+=n*row['own_after']
            for dst in row['targets']: edges[k][node,dst]+=n
        weights[node].update({'work':row['local_work'],'gain':row['local_saving'],
                              'source':row['macro_saving'],'calls':row['call_moves']*row['hits']})
        if node not in sites or sites[node]['value']<row['macro_saving']:
            sites[node]=witness(row)
    return seen,symbols,entries,edges,local,weights,sites


def rollup(directory,limit=40,advice=None):
    if limit<1: raise ValueError('nonpositive rank limit')
    summary=json.loads((directory/'summary.json').read_bytes())
    data=collect(directory/'observed.jsonl',len(summary['samples']))
    names,symbols,entries,edges,local,weights,sites=data
    totals=[]
    opportunities=defaultdict(Counter)
    hints=defaultdict(lambda:[0,0])
    invalid=set()
    for i,sample in enumerate(summary['samples']):
        direct=Counter()
        skipped=0
        for (node,target),number in edges[i].items():
            possible=symbols.get(target,())
            if len(possible)!=1:
                skipped+=number
                continue
            dest=possible[0]
            if dest not in entries[i] or (dest[0]!=node[0] and
                   (target.startswith('_ZL') or 'GLOBAL__N_' in target)):
                skipped+=number
                continue
            direct[node,dest]+=number
        results,owner,stats=condense(entries[i],local[i],direct)
        if advice is not None:
            incoming=Counter()
            for (a,b),number in direct.items(): incoming[b]+=number
            for (a,b),number in direct.items():
                child=results[owner[b]]
                key=(a,names[b])
                if owner[a]==owner[b] or incoming[b]>entries[i][b] or not child['charge']:
                    invalid.add(key)
                    continue
                hints[key][0]+=number*child['charge'][1]
                hints[key][1]+=number
        expected=summary['workloads'][i]
        if stats['exclusive']!=[expected['before'],expected['after']]:
            raise ValueError('profile and hierarchy disagree')
        totals.append(dict(sample=sample,ambiguous_or_missing_calls=skipped,**stats))
        for k,v in results.items():
            key=tuple(sorted(v['members']))
            r=opportunities[key]
            r['samples']+=1
            r['nested_cost']+=v['total'][0]
            r['nested_delta']+=v['total'][0]-v['total'][1]
            r['local_cost']+=v['local'][0]
            r['local_delta']+=v['local'][0]-v['local'][1]
            r['entries']+=v['entries']
            r['depth']=max(r['depth'],v['depth'])
    def evidence(node):
        return dict(unit=node[0],function=node[1],symbol=names[node],**weights[node],example=sites[node])
    def top(key):
        def rank(node): return weights[node][key]
        return [evidence(n) for n in sorted(names,key=rank,reverse=True)[:limit]]
    def descendant(key):
        item=opportunities[key]
        return item['nested_delta']-item['local_delta']
    ranked=sorted(opportunities,key=descendant,reverse=True)[:limit]
    if advice is not None:
        for key,(time,n) in hints.items():
            if key in invalid or not n: continue
            (unit,fn),target=key
            estimate=math.floor(time/n+0.5)
            if 0<estimate<(1<<20):
                advice.setdefault(unit,{})[fn,target]=estimate
    return dict(format='stx.nested.1',samples=totals,
                assumptions='Direct unambiguous names, observed entry counts and mean cost per external invocation. '
                    'Cycles are contracted. Inclusive components overlap. Only exclusive totals may be added.',
                by_macro=top('source'),by_work=top('work'),by_delta=top('gain'),
                by_repeated_work=repeated(directory/'observed.jsonl',entries,limit),
                by_inherited=[dict(members=[names[n] for n in k],**opportunities[k]) for k in ranked])
