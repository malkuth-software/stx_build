"""stats.py OUT.jsonl [BASE] : per compiler, paired per round against BASE (stock): totals over the files."""
import json,sys,statistics as st,collections
rows=[json.loads(l) for l in open(sys.argv[1])]; allrows=len(rows); rows=[r for r in rows if r.get("clean",True)]; print("records",allrows,"clean",len(rows)); base=sys.argv[2] if len(sys.argv)>2 else 'stock'
sha=collections.defaultdict(set); T=collections.defaultdict(lambda:[0,0,0]); F=collections.defaultdict(list)
for r in rows:
    sha[r['file']].add(r['sha']); t=T[(r['cc'],r['round'])]; t[0]+=r['ins']; t[1]+=r['cyc']; t[2]+=1
    F[(r['cc'],r['file'])].append((r['ins'],r['cyc']))
print('outputs identical across compilers:',all(len(s)==1 for s in sha.values()), {f:len(s) for f,s in sha.items() if len(s)>1})
nf=len(sha); ccs=sorted({c for c,_ in T}); rounds=sorted({k for _,k in T})
print('%d files, %d rounds complete for base'%(nf,sum(1 for k in rounds if T[(base,k)][2]==nf)))
print('%-22s %8s %6s %8s %6s %8s %s'%('compiler','ins%','se','cyc%','se','fileMed','n'))
for c in ccs:
    di=[];dc=[]
    for k in rounds:
        a=T[(c,k)]; b=T[(base,k)]
        if a[2]==nf and b[2]==nf: di.append(100*(a[0]/b[0]-1)); dc.append(100*(a[1]/b[1]-1))
    if len(di)<2: continue
    fm=st.mean(100*(st.median(i for i,_ in F[(c,f)])/st.median(i for i,_ in F[(base,f)])-1) for f in sha)
    se=lambda v:st.stdev(v)/len(v)**.5
    print('%-22s %+8.3f %6.3f %+8.3f %6.3f %+8.3f %d'%(c,st.mean(di),se(di),st.mean(dc),se(dc),fm,len(di)))
