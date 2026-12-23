import json,os,shlex,subprocess,sys,hashlib,time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
H=Path('/Volumes/Storage/priroda/coder'); L=Path('/Volumes/Storage/astra-build/stx-analysis-01a2968f'); S=L/'data/tier/stock'
out=H/'smoke'; out.mkdir(exist_ok=True)
db=json.loads((S/'compile_commands.json').read_text())
want=['Sema/SemaExpr.cpp','Lex/Lexer.cpp','Lex/PPExpressions.cpp','AST/ExprConstant.cpp','Basic/Diagnostic.cpp','Serialization/ASTWriter.cpp','Parse/ParseExpr.cpp','CodeGen/CGExpr.cpp','Support/APInt.cpp','Analysis/ValueTracking.cpp','IR/Verifier.cpp','CodeGen/MachineScheduler.cpp']
# The shaping settings by name. 'new' is the one under test; its first run
# also verifies the machine code. Extra settings: SMOKE_MODES=name,name.
SET={'new':dict(STX_READY='live',STX_SHAPING='on'),'machine':dict(STX_READY='live',STX_SHAPING='demands'),
     'ir':dict(STX_SHAPING='reorder'),'all':dict(STX_READY='live',STX_SHAPING='reorder'),'sinking':dict(STX_SHAPING='sinking'),'windows':dict(STX_SHAPING='windows'),
     'branches':dict(STX_SHAPING='branches')}
if os.environ.get('SMOKE_NEW'): SET['new']=dict(x.split('=') for x in os.environ['SMOKE_NEW'].split(','))
extra=[m for m in os.environ.get('SMOKE_MODES','').split(',') if m]
def one(job):
    w,mode,k=job
    r=[x for x in db if x['file'].endswith('/lib/'+w)][0]
    c=shlex.split(r['command']); o=out/f"{w.replace('/','_')}.{mode}{k}.o"
    c[c.index('-o')+1]=str(o); c[0]=str((H/'shaper' if mode!='stock' else S/'bin')/'clang-23')
    c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
    e=dict({k:v for k,v in os.environ.items() if not k.startswith('STX_')},TMPDIR=str(H/'tmp'))
    if mode in SET:
        st=out/f'stats-{mode}{k}'; st.mkdir(exist_ok=True)
        e.update(SET[mode],STX_NESTED=str(Path('/Volumes/Storage/priroda/boot/work/feedback/index.bin')),STX_SHAPE_STATS=str(st))
        if k==0: c+=['-mllvm','-verify-machineinstrs']
    t=time.time(); p=subprocess.run(c,cwd=r['directory'],env=e,capture_output=True,text=True)
    return job,p.returncode,time.time()-t,hashlib.sha256(o.read_bytes()).hexdigest()[:12] if p.returncode==0 else p.stderr[-600:]
jobs=[(w,m,k) for w in want for m,k in(('new',0),('new',1),('stock',0),('off',0),*[(x,0) for x in extra])]
with ThreadPoolExecutor(6) as x: res={j:(rc,t,h) for j,rc,t,h in x.map(one,jobs)}
for w in want:
    a,b,s=res[(w,'new',0)],res[(w,'new',1)],res[(w,'stock',0)]
    print(w,'rc',a[0],b[0],s[0],'same twice',a[2]==b[2],'differs from stock',a[2]!=s[2],'off is stock',res[(w,'off',0)][2]==s[2],'sec new %.1f stock %.1f'%(b[1],s[1]))
    if a[0] or b[0] or s[0]: print(a[2],b[2],s[2])

tot={}
def acc(t,r):
    for k,v in r.items():
        if isinstance(v,dict): acc(t.setdefault(k,{}),v)
        elif k.endswith('_depth'): t[k]=max(t.get(k,0),v)
        else: t[k]=t.get(k,0)+v
fs=sorted((out/'stats-new1').glob('unit*'))
for f in fs: acc(tot,json.loads(f.read_bytes()))
print(len(fs),'records'); a,b=tot['toll_x256']['before'],tot['toll_x256']['after']
for k in a: print('toll',k,a[k],f'{100*(b[k]/a[k]-1):+.3f}%' if a[k] else b[k])
for n,g in (('sink',tot['sink']['gate']),('macro',tot['macro']['gate']),('stall',tot['stall']['gate']),('branches',tot['branches']['gate']),('machine',tot['machine']['gate'])):
    print(n,{k:v for k,v in g.items() if not isinstance(v,dict)}); print('    lower',[g[k]['lower'] for k in ('before','proposed','committed')])
print({k:v for k,v in tot['sink'].items() if k!='gate'}); print({k:v for k,v in tot['branches'].items() if not isinstance(v,dict)}); print({k:v for k,v in tot['machine'].items() if not isinstance(v,dict)}); print({k:v for k,v in tot.items() if not isinstance(v,dict)})
