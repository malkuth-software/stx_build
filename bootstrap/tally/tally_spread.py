"""tally_spread.py BASE OUT1.jsonl OUT2.jsonl ... : does one run's standard error cover the next run?

For each compiler, the mean cycle and instruction differences against BASE in each run (as
tally_stats.py), their spread between runs, and chi-square = sum((m_i - m)^2 / se_i^2) with m the
weighted mean, on runs-1 degrees of freedom. The judge passes for a compiler when chi-square is
not beyond its 95% point; it passes when it passes for every compiler."""
import json,math,sys,statistics as st,collections
base=sys.argv[1]; files=sys.argv[2:]
def means(path):
    rows=[json.loads(l) for l in open(path)]; rows=[r for r in rows if r.get('clean',True)]
    T=collections.defaultdict(lambda:[0,0,0]); nf=len({r['file'] for r in rows})
    for r in rows: t=T[(r['cc'],r['round'])]; t[0]+=r['ins']; t[1]+=r['cyc']; t[2]+=1
    out={}
    for c in {c for c,_ in T}:
        di=[];dc=[]
        for k in sorted({k for _,k in T}):
            a=T[(c,k)]; b=T[(base,k)]
            if a[2]==nf and b[2]==nf: di.append(100*(a[0]/b[0]-1)); dc.append(100*(a[1]/b[1]-1))
        if len(dc)>1: out[c]=dict(cyc=(st.mean(dc),st.stdev(dc)/len(dc)**.5),ins=(st.mean(di),st.stdev(di)/len(di)**.5))
    return out
CHI95={1:3.84,2:5.99,3:7.81,4:9.49,5:11.07,6:12.59}
runs=[means(f) for f in files]
ok=True
for key in ('cyc','ins'):
    print('==',key)
    for c in sorted(set.intersection(*[set(r) for r in runs])):
        if c==base: continue
        m=[r[c][key][0] for r in runs]; s=[r[c][key][1] for r in runs]
        w=[1/x**2 for x in s]; mw=sum(a*b for a,b in zip(m,w))/sum(w)
        chi=sum((a-mw)**2*b for a,b in zip(m,w)); dof=len(m)-1; passed=chi<=CHI95.get(dof,99)
        if key=='cyc': ok&=passed
        print('%-14s runs %s  spread %.3f  mean se %.3f  chi2 %.2f on %d  %s'%(c,' '.join('%+.3f(%.3f)'%(a,b) for a,b in zip(m,s)),
              max(m)-min(m),st.mean(s),chi,dof,'pass' if passed else 'FAIL'))
print('judge passes on cycles:',ok)
