# What the finished code of each version would execute, block by block, from
# LLVM's own instruction-mix remarks and the recorded profile.
import json,os,re,shutil,sys
from collections import Counter,defaultdict
from pathlib import Path
sys.argv,arg=[sys.argv[0],'none'],sys.argv[1:]
exec(open(Path(os.environ['W'])/'scripts/price.py').read().split("names=sys.argv[1]")[0])
def mix(name,ver):
    prof=OUT/name/'p.profdata'; d=OUT/name/('mix-'+ver); shutil.rmtree(d,ignore_errors=True); (d/'st').mkdir(parents=True)
    e=dict(clean)
    if VERS[ver]: e.update(VERS[ver],STX_NESTED=INDEX,STX_SHAPE_STATS=str(d/'st'))
    def one(a):
        i,(f,fl)=a; y=d/f'{i}.yaml'
        run(['nice',*base,*fl,'-fprofile-use='+str(prof),'-fsave-optimization-record=yaml','-foptimization-record-passes=asm-printer|regalloc','-foptimization-record-file='+str(y),'-fdiagnostics-show-hotness','-c',f,'-o','/dev/null'],env=e,cwd=S)
        fn=defaultdict(Counter)
        for doc in y.read_text().split('\n...\n'):
            hot=re.search(r'^Hotness: +(\d+)',doc,re.M); func=re.search(r'^Function: +(.+)$',doc,re.M)
            if 'InstructionMix' not in doc or not hot or not func: continue
            h=int(hot[1])
            if not h: continue
            for op,n in re.findall(r"- INST_(\S+): +'(\d+)'",doc): fn[func[1].strip("'")][op]+=h*int(n)
        y.unlink(); return fn
    tot=defaultdict(Counter)
    for fn in pool.map(one,enumerate(P[name][0])):
        for k,c in fn.items(): tot[k]=c if k not in tot else tot[k]   # linkonce bodies count once
    return tot
name=arg[0]; vers=arg[1].split(','); a=mix(name,'stock'); A=sum(sum(c.values()) for c in a.values()); print(name,'stock',A)
for v in vers:
    b=mix(name,v); B=sum(sum(c.values()) for c in b.values()); print(f'== {v} {B} {100*(B/A-1):+.3f}%')
    ops=Counter()
    for k in set(a)|set(b):
        for o in set(a.get(k,{}))|set(b.get(k,{})): ops[o]+=b.get(k,Counter())[o]-a.get(k,Counter())[o]
    print('   by operation',[(o,f'{100*n/A:+.3f}') for o,n in sorted(ops.items(),key=lambda x:-abs(x[1]))[:14]])
    df=sorted(((sum(b.get(k,Counter()).values())-sum(a.get(k,Counter()).values()),k) for k in set(a)|set(b)),key=lambda x:-abs(x[0]))[:int(arg[2]) if len(arg)>2 else 6]
    for n,k in df: 
        dd=Counter(b.get(k,{})); dd.subtract(a.get(k,{})); print(f'   {100*n/A:+.3f}% {k[:95]}',[(o,f'{100*x/A:+.3f}') for o,x in sorted(dd.items(),key=lambda x:-abs(x[1]))[:6] if x])
