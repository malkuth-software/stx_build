# Run-time judge for register assignment and the machine stage
# (docs/registers.md), after the earlier judge.py.
#
# usage: registers_judge.py build | measure [rounds]
#   build    Clang built by the private compiler in each version below, one
#            tree at a time, kept only as its clang-23. Builds run only
#            while /Volumes/Storage/priroda/measure.lock is absent, and are
#            stopped while another agent holds it.
#   measure  under the lock: every built Clang, stock, and stock copied
#            under another name for the noise, compile the twelve Clang
#            files in interleaved random order, retired instructions and
#            cycles from the measure tool. The private compiler itself is
#            measured on the same jobs in versions ii-iv, which is the
#            compile time.
# Run on the M4 with env.sh sourced.
import hashlib,json,os,random,shlex,shutil,signal,socket,subprocess,sys,threading,time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
W=Path(os.environ['W']); L=Path('/Volumes/Storage/astra-build/stx-analysis-01a2968f'); S=L/'data/tier/stock'
# JUDGE names the directory of one judgement (default judge), so a later
# round starts from a fresh frozen compiler; JUDGE_VERSIONS picks versions.
A=W/os.environ.get('JUDGE','judge'); A.mkdir(exist_ok=True)
LOCK=Path('/Volumes/Storage/priroda/measure.lock')
INDEX='/Volumes/Storage/priroda/boot/work/feedback/index.bin'
MEASURE='/Volumes/Storage/priroda/boot/work/pmu/measure'
sys.path.insert(0,str(W/'tree/bootstrap/tools'))
from rounds import OPTIONS
# The versions: what the private compiler is asked to do while building
# Clang, and, for compile time, while compiling the twelve files.
# d-price: greedy after the third version's merge of copies, each
# function's price written to A/prices (the declared input of d-budget);
# d-budget: the third version, keeping greedy's allocation wherever greedy
# costs no more in the same model.
VERSIONS={'own':dict(STX_REGISTERS='own'),
          'c':dict(STX_SHAPING='demands',STX_READY='live',STX_STUDY='no-bunch'),
          'd':dict(STX_SHAPING='demands',STX_READY='live'),
          'd-own':dict(STX_SHAPING='demands',STX_READY='live',STX_REGISTERS='own'),
          'd-price':dict(STX_SHAPING='demands',STX_READY='live',STX_REGISTERS='price',
                         STX_REGISTERS_PRICES=str(A/'prices')),
          'd-budget':dict(STX_SHAPING='demands',STX_READY='live',STX_REGISTERS='budget',
                          STX_REGISTERS_GREEDY_PRICES=str(A/'greedy.prices'))}
if os.environ.get('JUDGE_VERSIONS'):
    VERSIONS={k:VERSIONS[k] for k in os.environ['JUDGE_VERSIONS'].split(',')}
WANT=['Lex/Lexer.cpp','Lex/PPExpressions.cpp','Basic/Diagnostic.cpp','Parse/ParseExpr.cpp','CodeGen/CGExpr.cpp',
      'Support/APInt.cpp','Analysis/ValueTracking.cpp','IR/Verifier.cpp','CodeGen/MachineScheduler.cpp','AST/Decl.cpp',
      'Sema/SemaStmt.cpp','MC/MCAssembler.cpp']
clean={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CMAKE_'))}


def foreign_lock():
    return LOCK.exists() and not (A/'holding').exists()


class Pauser(threading.Thread):
    """Stops the build while another agent measures, and lets it go on after."""
    def __init__(self,process):
        super().__init__(daemon=True); self.process=process; self.done=False; self.stopped=False
    def run(self):
        while not self.done:
            held=foreign_lock()
            if held and not self.stopped:
                os.killpg(self.process.pid,signal.SIGSTOP); self.stopped=True
                print(time.strftime('%T'),'lock held elsewhere: build stopped',flush=True)
            elif not held and self.stopped:
                os.killpg(self.process.pid,signal.SIGCONT); self.stopped=False
                print(time.strftime('%T'),'lock released: build continues',flush=True)
            time.sleep(10)


def run_build(args,env,log):
    p=subprocess.Popen(args,env=env,stdout=log,stderr=log,start_new_session=True)
    watch=Pauser(p); watch.start()
    code=p.wait(); watch.done=True
    if code: raise RuntimeError(f'{args[0]} failed ({code})')


def build():
    drv=A/'driver/bin'
    if not drv.exists():
        # A frozen copy of the private compiler, so later rebuilds of it do
        # not change what built which Clang.
        drv.mkdir(parents=True); shutil.copy2(W/'shaper/clang-23',drv/'clang-23'); (A/'driver/lib').symlink_to(S/'lib')
        for n in ('clang','clang++'): (drv/n).symlink_to('clang-23')
    (A/'driver.sha256').write_text(hashlib.sha256((drv/'clang-23').read_bytes()).hexdigest()+'\n')
    for name,mode in VERSIONS.items():
        out=A/('clang-'+name)
        if out.exists(): continue
        while foreign_lock():
            print(time.strftime('%T'),'waiting for the lock to be free',flush=True); time.sleep(60)
        t=A/'tree'; shutil.rmtree(t,ignore_errors=True)
        st=A/('stats-'+name); shutil.rmtree(st,ignore_errors=True); st.mkdir()
        tmp=A/'tmp'; tmp.mkdir(exist_ok=True)
        if 'STX_REGISTERS_PRICES' in mode:
            shutil.rmtree(A/'prices',ignore_errors=True); (A/'prices').mkdir()
        if 'STX_REGISTERS_GREEDY_PRICES' in mode and not (A/'greedy.prices').exists():
            raise RuntimeError('d-budget needs greedy.prices: build d-price first')
        e=dict(clean,CC=str(drv/'clang'),CXX=str(drv/'clang++'),SOURCE_DATE_EPOCH='1767225600',ZERO_AR_DATE='1',
               TMPDIR=str(tmp),STX_NESTED=INDEX,STX_SHAPE_STATS=str(st),**mode)
        with open(A/(name+'.log'),'wb') as log:
            start=time.time()
            run_build(['cmake','-G','Ninja','-S',str(L/'secondsrc/llvm'),'-B',str(t),*OPTIONS],e,log)
            run_build(['nice','-n','5','ninja','-C',str(t),'-j','4','clang'],e,log)
        shutil.copy2(t/'bin/clang-23',out); shutil.rmtree(t); shutil.rmtree(st)
        if 'STX_REGISTERS_PRICES' in mode:
            # One table, the prices of every function the build compiled.
            with open(A/'greedy.prices','w') as table:
                for f in sorted((A/'prices').glob('*.prices')): table.write(f.read_text())
        print(time.strftime('%T'),'built',name,f'{(time.time()-start)/60:.0f} min',flush=True)
    if not (A/'clang-twin').exists(): shutil.copy2(S/'bin/clang-23',A/'clang-twin')


def take_lock():
    while True:
        try:
            LOCK.mkdir()
            break
        except FileExistsError:
            print(time.strftime('%T'),'lock held, waiting',flush=True); time.sleep(60)
    (LOCK/'holder').write_text(f'{W} registers_judge.py measure, started {time.strftime("%F %T %Z")}\n')
    (A/'holding').write_text('1\n')


def drop_lock():
    (A/'holding').unlink(missing_ok=True)
    shutil.rmtree(LOCK,ignore_errors=True)


def measure(rounds,tag=''):
    built={'stock':(S/'bin/clang-23',{}),'twin':(A/'clang-twin',{})}
    # JUDGE_SKIP names built Clangs not timed (one byte-identical to another).
    skip=set(os.environ.get('JUDGE_SKIP','').split(','))
    for name in VERSIONS:
        if name not in skip: built['clang-'+name]=(A/('clang-'+name),{})
    # Compile time: the frozen private compiler doing each version's work.
    for name in ('own','c','d','d-own','d-price','d-budget'):
        if name not in VERSIONS: continue
        mode=dict(VERSIONS[name],STX_NESTED=INDEX)
        # Compile time writes no prices and prints no counts.
        mode.pop('STX_REGISTERS_STATS',None)
        if 'STX_REGISTERS_PRICES' in mode: mode['STX_REGISTERS_PRICES']=str(A/'tmp-prices')
        built['compile-'+name]=(A/'driver/bin/clang-23',mode)
    (A/'tmp-prices').mkdir(exist_ok=True)
    db=json.loads((S/'compile_commands.json').read_text()); rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in WANT}
    def one(job):
        w,n,k=job; r=rows[w]; c=shlex.split(r['command']); o=A/f"o-{w.replace('/','_')}-{n}-{k}.o"; cnt=Path(str(o)+'.counter')
        o.unlink(missing_ok=True); cnt.unlink(missing_ok=True)
        binary,env=built[n]
        c[c.index('-o')+1]=str(o); c[0]=str(binary); c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
        e=dict(clean,**env)
        if 'STX_NESTED' in env:
            st=A/f'st-{n}-{k}-{w.replace("/","_")}'; st.mkdir(exist_ok=True); e['STX_SHAPE_STATS']=str(st)
        subprocess.run([MEASURE,*c],cwd=r['directory'],env=e,check=True,capture_output=True)
        f=cnt.read_text().split(); h=hashlib.sha256(o.read_bytes()).hexdigest(); o.unlink(); cnt.unlink()
        return dict(file=w,cc=n,round=k,ins=int(f[1]),cyc=int(f[2]),sha=h)
    jobs=[]; rng=random.Random(5)
    for k in range(rounds):
        for w in WANT:
            names=list(built); rng.shuffle(names); jobs+=[(w,n,k) for n in names]
    take_lock()
    try:
        with ThreadPoolExecutor(2) as x: res=list(x.map(one,jobs))
    finally:
        drop_lock()
    (A/f'raw{tag}.json').write_text(json.dumps(res))
    report(res)


def summary(res):
    # Per version: the mean over files of the per-file median, paired by
    # round against stock, of instructions and cycles.
    names=sorted({r['cc'] for r in res if r['cc']!='stock'})
    med=lambda v:sorted(v)[len(v)//2]
    rounds=sorted({r['round'] for r in res}); out={}
    for n in names:
        mi=[]; mc=[]
        for w in WANT:
            pi=[]; pc=[]
            for k in rounds:
                a=[r for r in res if r['file']==w and r['cc']==n and r['round']==k][0]
                b=[r for r in res if r['file']==w and r['cc']=='stock' and r['round']==k][0]
                pi.append(a['ins']/b['ins']-1); pc.append(a['cyc']/b['cyc']-1)
            mi.append(med(pi)); mc.append(med(pc))
        out[n]=(100*sum(mi)/len(mi),100*sum(mc)/len(mc))
    return out


def spread(tags):
    # Cycle differences between two binaries drift between separate runs
    # (coordinator, 2026-12-23): each run's figure, and their range.
    runs=[summary(json.loads((A/f'raw{t}.json').read_text())) for t in tags]
    for n in sorted(runs[0]):
        ins=[r[n][0] for r in runs]; cyc=[r[n][1] for r in runs]
        print(f"{n:18} instructions "+' '.join(f'{x:+.2f}%' for x in ins)+f"   cycles "+' '.join(f'{x:+.2f}%' for x in cyc)+
              f"  (cycles from {min(cyc):+.2f}% to {max(cyc):+.2f}%)")


def report(res):
    names=sorted({r['cc'] for r in res},key=lambda n:(n!='stock',n!='twin',n))
    same=all(len({r['sha'] for r in res if r['file']==w and not r['cc'].startswith('compile-')})==1 for w in WANT)
    print('objects identical across the built Clangs:',same)
    med=lambda v:sorted(v)[len(v)//2]
    def stderr(v):
        m=sum(v)/len(v); return (sum((x-m)**2 for x in v)/(len(v)-1))**0.5/len(v)**0.5 if len(v)>1 else 0.0
    rounds=sorted({r['round'] for r in res})
    for n in names:
        if n=='stock': continue
        ins=[]; cyc=[]
        for w in WANT:
            # Paired by round: the same file, the same round, against stock.
            pi=[]; pc=[]
            for k in rounds:
                a=[r for r in res if r['file']==w and r['cc']==n and r['round']==k][0]
                b=[r for r in res if r['file']==w and r['cc']=='stock' and r['round']==k][0]
                pi.append(a['ins']/b['ins']-1); pc.append(a['cyc']/b['cyc']-1)
            ins.append(pi); cyc.append(pc)
        mi=[med(v) for v in ins]; mc=[med(v) for v in cyc]
        flat_i=[x for v in ins for x in v]; flat_c=[x for v in cyc for x in v]
        print(f"{n:16} instructions {100*sum(mi)/len(mi):+.2f}% ({100*stderr(flat_i):.2f})  cycles {100*sum(mc)/len(mc):+.2f}% ({100*stderr(flat_c):.2f})")


if __name__=='__main__':
    if sys.argv[1]=='build': build()
    elif sys.argv[1]=='measure': measure(int(sys.argv[2]) if len(sys.argv)>2 else 6,sys.argv[3] if len(sys.argv)>3 else '')
    elif sys.argv[1]=='spread': spread(sys.argv[2:])
    elif sys.argv[1]=='report': report(json.loads((A/'raw.json').read_text()))
