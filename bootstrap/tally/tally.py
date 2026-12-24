"""tally.py OUT.jsonl ROUNDS SEED [--copies K] [--fixed] name=path ...

The shared judge. Every compiler compiles the same files each round, shuffled, PAR (2) at a time,
counted by the measure launcher (tally_launch.cpp). What a run must not hold fixed, it varies inside the run, so that one
run's standard error covers what another run would show:

  * Placement. A binary's file pages are placed in physical memory once, when the file is
    written, and stay there. Each round every compiler gets K fresh byte copies (new files written
    from the bytes, never clones), the files of the round rotate over them, and the copies are
    deleted when the round ends. --fixed makes the copies once for the whole run instead (the old
    judge, kept for comparison).
  * Order. Each file's compilers are shuffled every round (SEED).

Each record keeps the copy used, the counters on performance cores, user, runnable and wall time,
the job running beside it when it started, and the round's thermal note (pmset -g therm). A
record is clean when no foreign compiler, linker or ninja ran during it; while one runs, the next
job waits. Run it under the measure lock: tally.sh does that.

Env: TALLY_ROOT (the caller's folder: tmp/ and logs/ go there, and its processes are not foreign),
TALLY_LAB (the lab folder whose data/tier/stock gives the compile commands and resource
directory), TALLY_MEASURE (the launcher built from tally_launch.cpp; default ./tally_launch beside this
file), FILES (default: the twelve judge files), PAR (2)."""
import hashlib,json,os,random,shlex,shutil,subprocess,sys,threading,time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

R=Path(os.environ['TALLY_ROOT']); L=Path(os.environ['TALLY_LAB']); S=L/'data/tier/stock'
MEASURE=Path(os.environ.get('TALLY_MEASURE',Path(__file__).resolve().parent/'tally_launch'))
(R/'tmp').mkdir(parents=True,exist_ok=True); (R/'logs').mkdir(parents=True,exist_ok=True)
args=sys.argv[1:]; copies=3; fixed=False
if '--copies' in args: i=args.index('--copies'); copies=int(args[i+1]); del args[i:i+2]
if '--fixed' in args: args.remove('--fixed'); fixed=True
out=Path(args[0]); rounds=int(args[1]); seed=int(args[2]); comp=dict(a.split('=',1) for a in args[3:])
want=os.environ.get('FILES','Lex/Lexer.cpp Lex/PPExpressions.cpp Basic/Diagnostic.cpp Parse/ParseExpr.cpp CodeGen/CGExpr.cpp Support/APInt.cpp Analysis/ValueTracking.cpp IR/Verifier.cpp CodeGen/MachineScheduler.cpp AST/Decl.cpp Sema/SemaStmt.cpp MC/MCAssembler.cpp').split()
db=json.loads((S/'compile_commands.json').read_text()); rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in want}
clean={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CMAKE_'))}
work=R/'tmp'/('tally-'+out.stem); shutil.rmtree(work,ignore_errors=True); work.mkdir(parents=True)
lock=threading.Lock(); free=list(range(int(os.environ.get('PAR','2'))*2)); running={}
image={n:Path(p).read_bytes() for n,p in comp.items()}

def foreign():
    # a running compiler, linker or ninja that is not ours; a stopped one (a guarded build held by
    # our lock) takes no time, and a shell or guard that only names one is not one
    o=[l.split(None,1) for l in subprocess.run(['ps','-axo','stat=,comm='],capture_output=True,text=True).stdout.splitlines()]
    return [c for s,c in (p for p in o if len(p)==2) if not s.startswith('T') and str(R) not in c
            and '/opt/homebrew/' not in c and os.path.basename(c).startswith(('ninja','clang','ld'))]

seen=[0.0]
def sampler():
    while True:
        if foreign(): seen[0]=time.time()
        time.sleep(1)
threading.Thread(target=sampler,daemon=True).start()

def place(tag):
    """K fresh copies of every compiler: new files written from the bytes."""
    made={}
    for n,data in image.items():
        for k in range(copies):
            d=work/tag/('%s-%d'%(n,k)); d.mkdir(parents=True)
            f=d/'clang-23'
            fd=os.open(f,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o755)
            with os.fdopen(fd,'wb') as h: h.write(data)
            made[(n,k)]=f
    return made

def therm():
    return ' '.join(subprocess.run(['pmset','-g','therm'],capture_output=True,text=True).stdout.split())

def one(job):
    w,n,k,c,exe,note=job
    busy=foreign()
    while busy:
        with lock, (R/'logs/paused.log').open('a') as fh: fh.write(time.ctime()+' '+busy[0][:120]+'\n')
        time.sleep(30); busy=foreign()
    t0=time.time()
    with lock:
        s=free.pop(); beside=sorted(v for v in running.values()); running[s]='%s|%s'%(n,w)
    try:
        o=R/f'tmp/j2out-{s}.o'; cnt=Path(str(o)+'.counter'); o.unlink(missing_ok=True); cnt.unlink(missing_ok=True)
        cmd=shlex.split(rows[w]['command']); cmd[cmd.index('-o')+1]=str(o); cmd[0]=str(exe)
        cmd[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
        subprocess.run([MEASURE,*cmd],cwd=rows[w]['directory'],env=clean,check=True,capture_output=True)
        f=list(map(int,cnt.read_text().split())); h=hashlib.sha256(o.read_bytes()).hexdigest(); o.unlink(); cnt.unlink()
    finally:
        with lock: running.pop(s,None); free.append(s)
    t1=time.time()
    rec=dict(clean=seen[0]<t0-2 and not foreign(),file=w,cc=n,round=k,copy=c,ins=f[1],cyc=f[2],pins=f[3],pcyc=f[4],
             user=f[5],sys=f[6],userp=f[7],runnable=f[8],pageins=f[9],energy=f[10],busy=f[13],ticks=f[14],start=round(t0,2),wall=round(t1-t0,3),
             beside=beside,therm=note,sha=h[:16])
    with lock, out.open('a') as fh: fh.write(json.dumps(rec)+'\n')
    return rec

rng=random.Random(seed); names=list(comp)
made=place('fixed') if fixed else None
for k in range(rounds):
    if not fixed: made=place('round-%d'%k)
    note=therm(); jobs=[]
    for i,w in enumerate(want):
        order=list(names); rng.shuffle(order)
        for n in order:
            c=(i+k)%copies
            jobs.append((w,n,k,c,made[(n,c)],note))
    with ThreadPoolExecutor(int(os.environ.get('PAR','2'))) as x: list(x.map(one,jobs))
    if not fixed: shutil.rmtree(work/('round-%d'%k))
shutil.rmtree(work,ignore_errors=True)
print('done',rounds*len(want)*len(names))
