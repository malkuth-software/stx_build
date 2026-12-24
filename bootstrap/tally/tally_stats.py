"""tally_stats.py OUT.jsonl BASE : judge records, per compiler against BASE.

Mean of the per-round paired differences of the file totals, and its standard error (as tally_stats.py).
Then the parts of the noise: for each compiler, the spread of its copies (the mean of each copy's
records, as log-ratios to the round's and file's mean over all compilers, against what the
scatter of single records predicts), the share of cycles on performance cores, and the clock
(cycles per user second)."""
import json,math,sys,statistics as st,collections
rows=[json.loads(l) for l in open(sys.argv[1])]; base=sys.argv[2]
allrows=len(rows); rows=[r for r in rows if r.get('clean',True)]
print('records',allrows,'clean',len(rows))
sha=collections.defaultdict(set)
for r in rows: sha[r['file']].add(r['sha'])
print('outputs identical across compilers:',all(len(s)==1 for s in sha.values()))
T=collections.defaultdict(lambda:[0,0,0])
for r in rows:
    t=T[(r['cc'],r['round'])]; t[0]+=r['ins']; t[1]+=r['cyc']; t[2]+=1
nf=len(sha); ccs=sorted({c for c,_ in T}); rounds=sorted({k for _,k in T})
def se(v): return st.stdev(v)/len(v)**.5
print('%-16s %8s %6s %8s %6s %3s'%('compiler','ins%','se','cyc%','se','n'))
result={}
for c in ccs:
    di=[];dc=[]
    for k in rounds:
        a=T[(c,k)]; b=T[(base,k)]
        if a[2]==nf and b[2]==nf: di.append(100*(a[0]/b[0]-1)); dc.append(100*(a[1]/b[1]-1))
    if len(di)<2: continue
    result[c]=dict(ins=st.mean(di),ins_se=se(di),cyc=st.mean(dc),cyc_se=se(dc),n=len(dc))
    print('%-16s %+8.3f %6.3f %+8.3f %6.3f %3d'%(c,st.mean(di),se(di),st.mean(dc),se(dc),len(dc)))
# copies: residual log cycles of each record against its (round, file) mean over all records
cell=collections.defaultdict(list)
for r in rows: cell[(r['round'],r['file'])].append(math.log(r['cyc']))
for r in rows: r['res']=100*(math.log(r['cyc'])-st.mean(cell[(r['round'],r['file'])]))
print('\ncopies: per compiler, sd of copy means (%) against the sd expected from single records')
for c in ccs:
    mine=[r for r in rows if r['cc']==c]
    by=collections.defaultdict(list)
    for r in mine: by[(r['round'],r.get('copy',0))].append(r['res'])
    means=[st.mean(v) for v in by.values() if len(v)>1]
    within=st.mean([st.variance(v) for v in by.values() if len(v)>1]) if means else float('nan')
    size=st.mean([len(v) for v in by.values()])
    if len(means)>1: print('%-16s copies %3d  sd of means %.3f  expected %.3f'%(c,len(means),st.stdev(means),math.sqrt(within/size)))
print('\nperformance-core share of cycles, and clock (cycles per user ns)')
for c in ccs:
    mine=[r for r in rows if r['cc']==c]
    if 'pcyc' not in mine[0]: break
    share=sum(r['pcyc'] for r in mine)/sum(r['cyc'] for r in mine)
    clock=st.median(r['cyc']/max(r['user'],1) for r in mine)
    print('%-16s P share %.4f  min record P share %.3f  cycles per user unit %.3f'%(c,share,min(r['pcyc']/r['cyc'] for r in mine),clock))
json.dump(result,open(sys.argv[1]+'.%s.json'%base,'w'))
