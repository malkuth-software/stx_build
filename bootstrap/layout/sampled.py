"""sampled.py SAMPLES.json A B [C D] : per file, the functions whose samples per run differ most
between compilers A and B (and, with C D, the interaction (A-B)-(C-D)). Samples are top of stack
at 1 ms from samples.py; the noise of a difference is estimated as sqrt(a+b) over the runs."""
import json,math,re,sys,collections
d=json.load(open(sys.argv[1])); runs=d.pop('runs'); names=sys.argv[2:]
files=sorted({k.split('|',1)[1] for k in d})
def norm(f):
    return re.sub(r'  \((clangsample-[^)]*|clang-23)\)$','  (clang)',f)
for w in files:
    c={n:collections.Counter() for n in names}
    for n in names:
        for f,v in d['%s|%s'%(n,w)].items(): c[n][norm(f)]+=v
    r={n:runs['%s|%s'%(n,w)] for n in names}
    tot={n:sum(v for f,v in c[n].items() if f.endswith('(clang)'))/r[n] for n in names}
    print('==',w,'runs',r,'clang samples per run',{n:round(t,1) for n,t in tot.items()})
    rows=[]
    for f in set().union(*[c[n] for n in names]):
        if not f.endswith('(clang)'): continue
        a,b=c[names[0]][f],c[names[1]][f]
        diff=a/r[names[0]]-b/r[names[1]]; noise=math.sqrt(a/r[names[0]]**2+b/r[names[1]]**2)
        inter=None
        if len(names)==4:
            x,y=c[names[2]][f],c[names[3]][f]
            inter=diff-(x/r[names[2]]-y/r[names[3]])
            noise=math.sqrt(a/r[names[0]]**2+b/r[names[1]]**2+x/r[names[2]]**2+y/r[names[3]]**2)
        rows.append((inter if inter is not None else diff,noise,a/r[names[0]],b/r[names[1]],f))
    rows.sort(key=lambda x:-abs(x[0]))
    label='(%s-%s)-(%s-%s)'%tuple(names) if len(names)==4 else '%s-%s'%tuple(names)
    print('%10s %7s %8s %8s  function'%(label[:10],'noise',names[0][:8],names[1][:8]))
    for v,s,a,b,f in rows[:15]: print('%+10.2f %7.2f %8.2f %8.2f  %s'%(v,s,a,b,f[:110]))
    print('sum of differences %+.2f samples per run'%sum(x[0] for x in rows))
