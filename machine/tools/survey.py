"""Summarize captured scheduling units without exporting symbols, paths or traces."""
import argparse
from collections import Counter,defaultdict
import gzip
import json
from pathlib import Path
import re
from statistics import median
from audit import verify,compare,same_input
from collect import check
from corpus import ARCHES,UNITS

KEYS=('before','after','predicate_before','predicate_after','worst_finish','worst_predicate')
FAMILIES=('fixed_vs_llvm','spread_vs_llvm','vs_llvm','admitted_vs_llvm','changed_vs_llvm')


def improve(d):
    return (d['after']<d['before'] or d['predicate_after']<d['predicate_before'])


def robust(d):
    return max(d['worst_finish'],d['worst_predicate'])<=0


def record(bucket,d):
    bucket['considered']+=1
    if 'skip' in d:
        bucket['unscored_'+d['skip']]+=1
        return
    bucket['compared']+=1
    for metric in ('finish','predicate'):
        key='predicate_' if metric=='predicate' else ''
        before=d[key+'before']
        after=d[key+'after']
        delta=after-before
        bucket[metric+'_ticks_before']+=before
        bucket[metric+'_ticks_after']+=after
        bucket[metric+'_earlier']+=int(delta<0)
        bucket[metric+'_later']+=int(delta>0)
        bucket[metric+'_can_lose']+=int(d['worst_'+metric]>0)
        bucket[metric+'_always_earlier']+=int(d['worst_'+metric]<0)
        bucket[metric+'_earlier_robust']+=int(delta<0 and robust(d))
    win=improve(d) and d['after']<=d['before'] and d['predicate_after']<=d['predicate_before']
    bucket['nominal_pareto']+=int(win)
    bucket['nominal_win_but_exposed']+=int(win and not robust(d))
    bucket['robust_pareto']+=int(win and robust(d))
    bucket['some_regression']+=int(not robust(d))
    if win and not robust(d) and 'high_finish' in d:
        endpoints=[d[p+m] for m in ('finish','predicate') for p in ('low_','high_')]
        bucket['requires_mixed_test']+=int(max(endpoints)<=0)


def review_location(item):
    file=item.get('file','')
    line=item.get('line',0)
    if not re.fullmatch(r'[a-zA-Z0-9_+\-]+\.(?:cpp|h|hpp|inc|def)',file) or line<=0:
        return ''
    return f'{file}:{line}'


def refs(edge):
    return tuple(review_location(edge[name]) for name in ('from','to'))


def stream(directory,name,mode):
    with gzip.open(directory/(name+'.'+mode+'.jsonl.gz')) as src:
        for row in src: yield json.loads(row)


def distribution(values):
    seq=sorted(values)
    check(seq,'empty timings')
    return dict(sum=sum(seq),median=median(seq),p95=seq[(len(seq)*95-1)//100])


def timer(group):
    sums={key:distribution(ns) for key,ns in group.items()}
    def total(key):
        return sums[key]['sum']
    available=total('picks')-total('clock')
    check(available>0,'unusable clock calibration')
    handoff=total('mask')+total('properties')
    extra=handoff+total('rank')+total('screen')
    return dict(ns=sums,regions=len(group['dag']),adjusted_pick_ns=available,
                mask_pct_of_pick=round(100*total('mask')/available,2),
                handoff_pct_of_pick=round(100*handoff/available,2),
                full_pct_of_pick=round(100*extra/available,2))


class Survey:
    def __init__(self,arch):
        self.arch=arch
        self.totals=Counter()
        self.status=Counter()
        self.screen=Counter()
        self.properties=Counter()
        self.queries=Counter()
        self.moves={k:Counter() for k in FAMILIES}
        self.timing={k:defaultdict(list) for k in ('all','priced','accepted')}
        self.sources=[]
        self.sites=Counter()
        self.branches=Counter()
        self.units=Counter()
        self.ticker=Counter()

    def aliases(self,b,source):
        for edge in b['details']['alias']:
            query=edge['query']
            self.queries[query]+=1
            if query!='may_alias': continue
            self.totals['may_alias_sole']+=int(edge['sole'])
            if 'if_independent' not in edge: continue
            self.totals['may_alias_screened']+=1
            dt=edge['if_independent']
            dp=edge['if_predicate']
            if not (dt or dp): continue
            self.totals['may_alias_wait']+=1
            locations=refs(edge)
            if all(locations):
                self.totals['may_alias_located']+=1
                self.sites[(source,*locations,dt,dp)]+=1

    def observe(self,b):
        totals=self.totals
        totals['regions']+=1
        totals['instructions']+=b['n']
        self.status[b['status']]+=1
        timing=b['timing']
        for label,mode in self.timing.items():
            if label=='priced' and b['status']!='priced': continue
            if label=='accepted' and b.get('screen')!='accepted': continue
            for key,x in timing.items():
                if key!='pick_calls': mode[key].append(x)
        totals['pick_calls']+=timing['pick_calls']
        if 'facts' not in b: return
        f=b['facts']
        self.properties.update(f)
        totals['order_checked']+=1
        totals['instructions_checked']+=b['n']
        totals['regions_with_pressure']+=int(b['traced_pressure'])
        totals['possible_alias_regions']+=int(f['may']>0)
        totals['unknown_width_regions']+=int(f['unknown']>0)
        totals['branch_producers_recognized']+=int(bool(b['predicate']))
        totals['target_line_differs']+=int(b['target_line']!=b['line'])
        totals['unsupported_memory']+=int(f['unknown']+f['ordered']+f['atomic']>0)
        if b['status']!='priced':
            check('screen' not in b and b['ties']==0,'unsupported rank')
            return
        check(not (f['unknown'] or f['unsafe'] or f['atomic'] or f['ordered'] or f['barriers'] or f['missing_inputs']),
              'missing exclusion')
        check(b['line']==(128 if self.arch=='arm64' else 64),'missing line profile')
        self.screen[b['screen']]+=1
        self.units[b['n']]+=1
        totals['priced_predicates']+=int(bool(b['predicate']))
        totals['priced_instructions']+=b['n']
        totals['priced_memory']+=int(f['reads']+f['writes']>0)
        totals['priced_with_ties']+=int(b['ties']>0)
        totals['priced_with_conflict']+=int(b['reversed']>0)
        totals['eligible_ties']+=b['ties']
        totals['baseline_conflicts']+=b['reversed']
        verify(b,b['actual'])
        if 'candidate' not in b: return
        verify(b,b['candidate'],True)
        check(b['candidate']==(b['spread'] if not b['predicate'] else b['candidate']),'spread mismatch')
        totals['spread_changes_fixed']+=int(b['fixed']!=b['spread'])
        totals['predicate_changes_spread']+=int(b['candidate']!=b['spread'])
        for key in FAMILIES[:3]: record(self.moves[key],b[key])
        d=b['vs_input']
        if 'supports' in d: self.ticker[d['supports']]+=1
        if b['screen']=='accepted':
            check(robust(d) and improve(d),'admission mismatch')
            record(self.moves['admitted_vs_llvm'],b['vs_llvm'])
        if b['predicate'] and b['candidate']!=b['spread']:
            a=b['spread_vs_llvm']
            c=b['vs_llvm']
            if 'skip' not in a and 'skip' not in c:
                totals['promotion_comparable']+=1
                totals['promotion_earlier']+=int(c['predicate_after']<a['predicate_after'])
                totals['promotion_later_finish']+=int(c['after']>a['after'])

    def pair(self,b,t,source):
        self.observe(b)
        if 'details' in b: self.aliases(b,source)
        if 'details' in t: self.totals['trial_order_checked']+=1
        if t['status']=='priced': verify(t,t['actual'])
        if not same_input(b,t):
            self.totals['different_input']+=1
            return
        if b['status']!='priced': return
        check(t.get('candidate')==b.get('candidate') and t['screen']==b['screen'],'unstable proposal')
        self.totals['matched_priced']+=1
        if b['actual']==t['actual']: return
        check(t['screen']=='accepted' and t['reversed']>0,'unattributed order change')
        self.totals['changed']+=1
        self.totals['whole_suggestion_realized']+=int(b['candidate']==t['actual'])
        self.totals['changed_predicate_regions']+=int(bool(b['predicate']))
        delta=compare(self.arch,b,b['actual'],t['actual'])
        record(self.moves['changed_vs_llvm'],delta)
        # Independent reference. Also covers cases where LLVM chose to
        # disregard a weak preference in the baseline.
        check('skip' not in delta,'unavailable realized clock')
        for key,other in [('actual_price',b),('actual_price',t),('vs_llvm',b)]:
            check_price=other[key]
            if 'skip' in check_price: continue
            if key=='vs_llvm':
                local=compare(self.arch,b,b['actual'],b['candidate'])
            else:
                local=compare(self.arch,b,list(range(b['n'])),other['actual'])
            check(all(local[k]==check_price[k] for k in KEYS),'independent clock mismatch')
            self.totals['independent_rechecks']+=1
        if b['predicate'] and delta['predicate_after']<delta['predicate_before'] and robust(delta):
            for op in b['details']['ops']:
                if op['predicate'] and review_location(op):
                    self.branches[(source,review_location(op),delta['predicate_before'],
                                   delta['predicate_after'],delta['before'],delta['after'])]+=1

    def consume(self,folder,k,source):
        stem=f'{k:02}-{self.arch}'
        job=json.loads((folder/(stem+'.json')).read_bytes())
        check(job['input']['source']==source and job['input']['arch']==self.arch,'unexpected unit')
        s,t=job['stock'],job['trial']
        check(job['detail']==dict(s,regions=t['regions']),'observer not transparent')
        check(t['regions']>0,'missing regions')
        start=self.totals.copy()
        for i,(b,c) in enumerate(zip(stream(folder,stem,'detail'),stream(folder,stem,'trial'),strict=True),1):
            check(i==b['id']==c['id'],'ordering mismatch')
            self.pair(b,c,source)
        counts=self.totals-start
        check(counts['regions']==t['regions'],'truncated observation')
        self.sources.append(dict(unit=source,object_changed=s['object_sha']!=t['object_sha'],
            stock_disassembly_lines=s['instructions'],trial_disassembly_lines=t['instructions'],
            regions=t['regions'],changed=counts['changed'],different_input=counts['different_input']))
        print(stem,t['regions'],counts['changed'],counts['different_input'],flush=True)

    def finish(self):
        examples=[dict(unit=k[0],sender=k[1],receiver=k[2],finish_saved=k[3],
                       predicate_saved=k[4],occurrences=v) for k,v in self.sites.most_common(15)]
        branches=[dict(unit=k[0],producer=k[1],predicate_before=k[2],predicate_after=k[3],
                    finish_before=k[4],finish_after=k[5],occurrences=v) for k,v in self.branches.most_common(10)]
        return dict(status=self.status,screen=self.screen,totals=self.totals,inventory=self.properties,
                    alias_queries=self.queries,comparisons=self.moves,alias_review=examples,
                    predicate_examples=branches,timing={k:timer(v) for k,v in self.timing.items()},
                    units=self.sources,priced_by_length=self.units,path_supports=self.ticker)


def survey(a):
    data={}
    for arch in ARCHES:
        result=Survey(arch)
        for k,source in enumerate(UNITS[:a.units]): result.consume(a.capture,k,source)
        data[arch]=result.finish()
    a.out.write_text(json.dumps(data,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('capture',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--units',type=int,default=len(UNITS),choices=range(1,len(UNITS)+1))
    survey(p.parse_args())
