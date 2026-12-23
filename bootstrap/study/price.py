# Predicted work against retired instructions. Everything is built from one
# profile, so the prediction uses the counts of the very run it is held to.
import json,os,re,shlex,shutil,subprocess,sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
W=Path(os.environ['W']); S=Path(os.environ['STOCK']); CC=W/'shaper/clang-23'; OUT=W/'price'; OUT.mkdir(exist_ok=True)
INDEX='/Volumes/Storage/priroda/boot/work/feedback/index.bin'
SDK=subprocess.check_output(['xcrun','--show-sdk-path'],text=True).strip()
base=[str(CC),'--driver-mode=g++','-resource-dir',str(S/'lib/clang/23'),'-isysroot',SDK]
# C sources need the C driver; the C++ one rejects their atomics.
def driver(f): return [base[0],'--driver-mode=gcc',*base[2:]] if str(f).endswith('.c') else base
clean={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
VERS={'stock':{},'default':dict(STX_SHAPING='on',STX_READY='live'),'all':dict(STX_SHAPING='reorder',STX_READY='live'),'sinking':dict(STX_SHAPING='sinking'),'windows':dict(STX_SHAPING='windows'),'branches':dict(STX_SHAPING='branches'),'machine':dict(STX_SHAPING='demands',STX_READY='live')}
C=W/'core'; T=W/'tree'
eng=[C/'src'/f for f in('encoder.cpp','program.cpp','image.cpp','flow.cpp','dispatch.cpp','ready.cpp','residency.cpp','bound.cpp','window.cpp','blocks.cpp','reserve.cpp','order.cpp','stalls.cpp','regions.cpp','hierarchy.cpp','expand.cpp','bounds.cpp','validate.cpp')]
ef=['-std=c++20','-O3','-DNDEBUG','-w','-I',C/'include','-I',C/'src','-I',T/'scheduler/llvm','-I',T/'bootstrap/llvm']
P={}
def prog(n,src,args): P[n]=([(x,ef) for x in src],args)
prog('program',[*eng,C/'tests/program.cpp'],[])
prog('replay',[*eng,C/'tests/replay.cpp'],[])
prog('hierarchy',[*eng,C/'tests/hierarchy.cpp'],[C/'examples/nested.flow'])
prog('dispatch',[*eng,C/'tests/dispatch.cpp'],[C/'examples/shuffleboard/shuffled.flow'])
prog('order',[*eng,C/'tests/order.cpp'],[])
prog('gate',[*eng,T/'scheduler/llvm/gate.cpp',T/'scheduler/llvm/study.cpp',T/'bootstrap/tests/gate.cpp'],[])
prog('network',[T/'bootstrap/llvm/network.cpp',T/'bootstrap/llvm/bounds.cpp',T/'bootstrap/tests/network.cpp'],[])
db=json.loads((S/'compile_commands.json').read_text()); byout={str((Path(r['directory'])/r['output'])):r for r in db}
src=re.search(r'(\S+/llvm)/lib/Support/APInt.cpp',next(r['command'] for r in db if r['file'].endswith('/Support/APInt.cpp')))[1]
def tool(name,args):
    objs=[]
    for line in subprocess.check_output(['ninja','-t','commands',name],cwd=S,text=True).splitlines():
        m=re.search(r' -o (\S+\.o) -c (\S+)$',line)
        if m and (S/m[1]).as_posix() in byout: objs.append(byout[(S/m[1]).as_posix()])
    lst=[]
    for r in objs:
        c=shlex.split(r['command']); o=c.index('-o'); del c[o:o+2]; c.remove('-c'); c=[x for x in c[1:] if x!=r['file']]
        # no precompiled headers, they belong to another compiler run
        k=[];i=0
        while i<len(c):
            if c[i]=='-Xclang' and c[i+1] in('-include-pch','-include'): i+=4; continue
            k.append(c[i]); i+=1
        lst.append((Path(r['file']),k+['-w']))
    P[name]=(lst,args)
tool('llvm-min-tblgen',['-gen-intrinsic-enums','-I',src+'/include',src+'/include/llvm/IR/Intrinsics.td','-o','/dev/null'])
def run(cmd,**k):
    p=subprocess.run([str(x) for x in cmd],capture_output=True,text=True,**k)
    if p.returncode: raise SystemExit(f"FAILED {' '.join(map(str,cmd))[-500:]}\n{p.stderr[-1800:]}")
    return p
pool=ThreadPoolExecutor(6)
def build(name,ver,extra):
    d=OUT/name/ver; shutil.rmtree(d,ignore_errors=True); (d/'st').mkdir(parents=True)
    e=dict(clean); 
    if ver in VERS and VERS[ver]: e.update(VERS[ver],STX_NESTED=INDEX,STX_SHAPE_STATS=str(d/'st'))
    def one(a):
        i,(f,fl)=a; o=d/f'{i}-{f.stem}.o'; run(['nice',*driver(f),*fl,*extra,'-c',f,'-o',o],env=e,cwd=S); return o
    objs=list(pool.map(one,enumerate(P[name][0])))
    gen=[x for x in extra if 'generate' in x]
    run([*(['clang++','-isysroot',SDK,*gen] if gen else base),*objs,'-Wl,-dead_strip','-lz','-lcurses','-o',d/'prog'],env=clean)
    for o in objs: o.unlink()
    toll={'before':0,'after':0,'sb':0,'sa':0}
    for f in (d/'st').glob('unit*'):
        r=json.loads(f.read_bytes())['toll_run']
        toll['before']+=r['before']['instructions'];toll['after']+=r['after']['instructions'];toll['sb']+=r['before']['saves'];toll['sa']+=r['after']['saves']
    return toll
def measure(name,ver,n=5):
    best=None;out=None
    for _ in range(n):
        p=run(['/usr/bin/time','-l',OUT/name/ver/'prog',*P[name][1]],env=clean)
        i=int(re.search(r'(\d+)\s+instructions retired',p.stderr)[1]); c=int(re.search(r'(\d+)\s+cycles elapsed',p.stderr)[1])
        best=(min(i,best[0]),min(c,best[1])) if best else (i,c); out=p.stdout
    return best,out
names=sys.argv[1].split(',') if len(sys.argv)>1 and sys.argv[1] else list(P); vers=sys.argv[2].split(',') if len(sys.argv)>2 else list(VERS)
plain=len(sys.argv)>3
for name in names:
    use=[]
    if not plain:
        build(name,'gen',['-fprofile-generate='+str(OUT/name/'raw')]); shutil.rmtree(OUT/name/'raw',ignore_errors=True)
        run([OUT/name/'gen/prog',*P[name][1]],env=clean); prof=OUT/name/'p.profdata'
        run(['llvm-profdata','merge','-o',prof,*list((OUT/name/'raw').glob('*.profraw'))]); use=['-fprofile-use='+str(prof)]; shutil.rmtree(OUT/name/'gen')
    ref=None
    for v in vers:
        toll=build(name,v,use); (i,c),o=measure(name,v)
        if ref is None: ref=(i,c,o)
        assert o==ref[2],name+' '+v+' output differs'
        pct=lambda a,b:f'{100*(b/a-1):+.3f}%' if a else '-'
        print(f"{name:16}{v:9} retired {i:>13} {pct(ref[0],i)} cycles {c:>12} {pct(ref[1],c)}"+(f" | predicted {toll['before']} {pct(toll['before'],toll['after'])} saves {toll['sb']} {pct(toll['sb'],toll['sa'])}" if toll['before'] else ''),flush=True)
