# Real programs, each built by stock and by shaped compilers from one profile:
# retired instructions and cycles, against the work the finished machine
# code predicts.
#
# usage: price.py [programs] [versions] [rounds]
#   programs  comma separated, empty for all
#   versions  comma separated names from VERS; stock comes first by itself
#   rounds    measured runs of every build, interleaved (default 5)
#
# Noise: 'twin' is stock built a second time under another name. Its
# difference from stock is what two identical builds differ by.
# Prediction: every finished machine basic block's instructions times its
# count from the same profile (LLVM's InstructionMix remarks with hotness),
# summed over the program's functions. Spills and reloads come the same way
# from the register allocator's own remarks, so they are the ones really in
# the code. The IR estimate (toll_run) is printed beside them.
import hashlib,json,os,re,shlex,shutil,statistics,subprocess,sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
W=Path(os.environ['W']); S=Path(os.environ['STOCK']); CC=W/'shaper/clang-23'; OUT=W/'price'; OUT.mkdir(exist_ok=True)
INDEX='/Volumes/Storage/priroda/boot/work/feedback/index.bin'
SDK=subprocess.check_output(['xcrun','--show-sdk-path'],text=True).strip()
base=[str(CC),'--driver-mode=g++','-resource-dir',str(S/'lib/clang/23'),'-isysroot',SDK]
# C sources need the C driver; the C++ one rejects their atomics.
def driver(f): return [base[0],'--driver-mode=gcc',*base[2:]] if str(f).endswith('.c') else base
clean={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
VERS={'stock':{},'twin':{},'default':dict(STX_SHAPING='on',STX_READY='live'),
      'all':dict(STX_SHAPING='reorder',STX_READY='live'),'sinking':dict(STX_SHAPING='sinking'),
      'windows':dict(STX_SHAPING='windows'),'branches':dict(STX_SHAPING='branches'),
      'machine':dict(STX_SHAPING='demands',STX_READY='live'),
      'evictions':dict(STX_SHAPING='on',STX_READY='live',STX_STUDY='evictions')}
# Settings under study: name:KEY=VALUE/KEY=VALUE, several separated by ';'.
for item in filter(None,os.environ.get('PRICE_EXTRA','').split(';')):
    name,_,spec=item.partition(':'); VERS[name]=dict(x.split('=') for x in spec.split('/'))
# The workload is frozen once, so that every build of a program compiles the
# same sources however the trees under study change.
WL=W/'workload'
if not WL.exists():
    for part in ('src','include','tests','examples'): shutil.copytree(W/'core'/part,WL/'core'/part)
    for part in ('scheduler/llvm','bootstrap/llvm','bootstrap/tests'): shutil.copytree(W/'tree'/part,WL/'tree'/part)
C=WL/'core'; T=WL/'tree'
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
pool=ThreadPoolExecutor(int(os.environ.get('PRICE_JOBS','6')))
NUM=r"'?([-+0-9.eE]+)'?"
def remarks(y):
    # Per function: instructions by block count, and spills, reloads and
    # folded reloads by block count, from one object's remarks.
    fn={}
    for doc in y.read_text().split('\n--- '):
        hot=re.search(r'^Hotness: +(\d+)',doc,re.M); func=re.search(r'^Function: +(.+)$',doc,re.M)
        if not hot or not func: continue
        h=int(hot[1]); f=func[1].strip("'"); r=fn.setdefault(f,[0,0.0,0.0,0.0,Counter()])
        if re.search(r'^Name: +InstructionMix$',doc,re.M):
            for op,n in re.findall(r"- INST_(\S+): +'(\d+)'",doc):
                r[0]+=h*int(n); r[4][op]+=h*int(n)
        elif re.search(r'^Name: +SpillReloadCopies$',doc,re.M):
            for i,key in ((1,'TotalSpillsCost'),(2,'TotalReloadsCost'),(3,'TotalFoldedReloadsCost')):
                m=re.search(r'- '+key+r': +'+NUM,doc)
                if m: r[i]+=h*float(m[1])
    return fn
def build(name,ver,use):
    d=OUT/name/ver; shutil.rmtree(d,ignore_errors=True); (d/'st').mkdir(parents=True)
    e=dict(clean)
    if VERS.get(ver): e.update(VERS[ver],STX_NESTED=INDEX,STX_SHAPE_STATS=str(d/'st'))
    mark=['-fsave-optimization-record=yaml','-foptimization-record-passes=asm-printer|regalloc','-fdiagnostics-show-hotness'] if use else []
    def one(a):
        i,(f,fl)=a; o=d/f'{i}-{f.stem}.o'; y=d/f'{i}.yaml'
        run(['nice',*driver(f),*fl,*use,*mark,*([f'-foptimization-record-file={y}'] if use else []),'-c',f,'-o',o],env=e,cwd=S)
        fn=remarks(y) if use else {}
        if use: y.unlink()
        return o,fn
    done=list(pool.map(one,enumerate(P[name][0])))
    objs=[o for o,_ in done]; funcs={}
    for _,fn in done:
        for k,v in fn.items(): funcs.setdefault(k,v)   # a linkonce body counts once
    gen=[x for x in use if 'generate' in x]
    run([*(['clang++','-isysroot',SDK,*gen] if gen else base),*objs,'-Wl,-dead_strip','-lz','-lcurses','-o',d/'prog'],env=clean)
    for o in objs: o.unlink()
    pred={'work':sum(v[0] for v in funcs.values()),'spills':sum(v[1] for v in funcs.values()),
          'reloads':sum(v[2] for v in funcs.values()),'folded':sum(v[3] for v in funcs.values())}
    toll={'before':0,'after':0,'saves_before':0,'saves_after':0,'calls':0,'peaks':0,'widest':0}
    for f in (d/'st').glob('unit*'):
        r=json.loads(f.read_bytes())['toll_run']
        toll['before']+=r['before']['instructions']; toll['after']+=r['after']['instructions']
        toll['saves_before']+=r['before']['saves']; toll['saves_after']+=r['after']['saves']
        for k in ('calls','peaks','widest'): toll[k]+=r['before'].get(k,0)
    return pred,toll,hashlib.sha256((d/'prog').read_bytes()).hexdigest()[:12],funcs
def measure(name,ver):
    p=run(['/usr/bin/time','-l',OUT/name/ver/'prog',*P[name][1]],env=clean)
    i=int(re.search(r'(\d+)\s+instructions retired',p.stderr)[1]); c=int(re.search(r'(\d+)\s+cycles elapsed',p.stderr)[1])
    return i,c,p.stdout
def pct(a,b): return 100.0*(b/a-1.0) if a else 0.0
names=sys.argv[1].split(',') if len(sys.argv)>1 and sys.argv[1] else list(P)
vers=['stock']+[v for v in (sys.argv[2].split(',') if len(sys.argv)>2 and sys.argv[2] else [v for v in VERS if v!='stock']) if v!='stock']
rounds=int(sys.argv[3]) if len(sys.argv)>3 else 5
record={}
for name in names:
    build(name,'gen',['-fprofile-generate='+str(OUT/name/'raw')]); shutil.rmtree(OUT/name/'raw',ignore_errors=True)
    run([OUT/name/'gen/prog',*P[name][1]],env=clean); prof=OUT/name/'p.profdata'
    run(['llvm-profdata','merge','-o',prof,*list((OUT/name/'raw').glob('*.profraw'))]); shutil.rmtree(OUT/name/'gen')
    use=['-fprofile-use='+str(prof)]
    built={v:build(name,v,use) for v in vers}
    runs={v:[] for v in vers}; ref=None
    for r in range(rounds):
        for v in vers:
            i,c,o=measure(name,v)
            if ref is None: ref=o
            if o!=ref: raise SystemExit(name+' '+v+' output differs')
            runs[v].append((i,c))
    rec=record[name]={}
    for v in vers:
        pred,toll,digest,funcs=built[v]; s=runs['stock']; m=runs[v]
        di=statistics.median(pct(a[0],b[0]) for a,b in zip(s,m)); dc=statistics.median(pct(a[1],b[1]) for a,b in zip(s,m))
        p0=built['stock'][0]
        rec[v]=dict(digest=digest,retired=[x[0] for x in m],cycles=[x[1] for x in m],d_retired=di,d_cycles=dc,predicted=pred,toll=toll,
                    d_predicted=pct(p0['work'],pred['work']))
        print(f"{name:16}{v:9}{digest} retired {statistics.median(x[0] for x in m):>13.0f} {di:+.3f}% cycles {statistics.median(x[1] for x in m):>12.0f} {dc:+.3f}%"
              f" | predicted {pred['work']:.0f} {pct(p0['work'],pred['work']):+.3f}% spills {pred['spills']:.0f} reloads {pred['reloads']:.0f} folded {pred['folded']:.0f}"
              +(f" | IR toll {toll['before']} {pct(toll['before'],toll['after']):+.3f}% saves {toll['saves_before']} {pct(toll['saves_before'],toll['saves_after']):+.3f}%"
               f" (calls {toll['calls']} peaks {toll['peaks']} widest {toll['widest']})" if toll['before'] else ''),flush=True)
        if os.environ.get('PRICE_DETAIL') and v!='stock':
            # Where the predicted work moved: by operation, then by function.
            a=built['stock'][3]; ops=Counter()
            for k in set(a)|set(funcs):
                ops.update(funcs.get(k,[0,0,0,0,Counter()])[4]); ops.subtract(a.get(k,[0,0,0,0,Counter()])[4])
            tot=max(p0['work'],1)
            print('   by operation',[(o,f'{100*n/tot:+.3f}') for o,n in sorted(ops.items(),key=lambda x:-abs(x[1]))[:10] if n])
            df=sorted(((funcs.get(k,[0])[0]-a.get(k,[0])[0],k) for k in set(a)|set(funcs)),key=lambda x:-abs(x[0]))[:5]
            for n,k in df: print(f'   {100*n/tot:+.3f}% {k[:100]}')
    (OUT/'results.json').write_text(json.dumps(record,indent=1))
