"""judge.py OUT.jsonl ROUNDS SEED name=path ... : every compiler compiles the same 12 Clang files each round, shuffled, 2 at a time, counted.
From repeats/tools/judge.py; ROOT (env LAYOUT_ROOT) holds tools/measure, tmp and logs, and its own compiles are not foreign. LAB (env LAYOUT_LAB) holds the stock tree."""
import hashlib,json,os,random,shlex,subprocess,sys,threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
R=Path(os.environ['LAYOUT_ROOT']); L=Path(os.environ['LAYOUT_LAB']); S=L/'data/tier/stock'
out=Path(sys.argv[1]); rounds=int(sys.argv[2]); seed=int(sys.argv[3]); comp=dict(a.split('=',1) for a in sys.argv[4:])
want=os.environ.get('FILES','Lex/Lexer.cpp Lex/PPExpressions.cpp Basic/Diagnostic.cpp Parse/ParseExpr.cpp CodeGen/CGExpr.cpp Support/APInt.cpp Analysis/ValueTracking.cpp IR/Verifier.cpp CodeGen/MachineScheduler.cpp AST/Decl.cpp Sema/SemaStmt.cpp MC/MCAssembler.cpp').split()
db=json.loads((S/'compile_commands.json').read_text()); rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in want}
clean={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CMAKE_'))}
slots=threading.local(); lock=threading.Lock(); free=[0,1,2,3]
def others():
    # a stopped process (state T, e.g. a guarded build held by our lock) takes no time and is not foreign
    o=[l.split(None,1) for l in subprocess.run(["ps","-axo","stat=,command="],capture_output=True,text=True).stdout.splitlines()]
    o=[p[1] for p in o if len(p)==2 and not p[0].startswith("T")]
    # foreign means the program itself is a compiler, linker or ninja, not a shell or guard naming one
    def prog(l): return os.path.basename(l.split()[0]) if l.split() else ''
    return [l for l in o if prog(l).startswith(("ninja","clang","ld")) and str(R) not in l and "/opt/homebrew/" not in l and not l.startswith("(")]
seen=[0.0]
def sampler():
    import time
    while True:
        if others(): seen[0]=time.time()
        time.sleep(1)
threading.Thread(target=sampler,daemon=True).start()
def one(job):
    w,n,k=job
    import time
    busy=others()
    while busy:
        with lock, (R/"logs/paused.log").open("a") as fh: fh.write(time.ctime()+" "+busy[0][:120]+chr(10))
        time.sleep(60); busy=others()
    t0=time.time()
    with lock: s=free.pop()
    try:
        o=R/f'tmp/out-{s}.o'; cnt=Path(str(o)+'.counter'); o.unlink(missing_ok=True); cnt.unlink(missing_ok=True)
        c=shlex.split(rows[w]['command']); c[c.index('-o')+1]=str(o); c[0]=comp[n]; c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
        subprocess.run([R/'tools/measure',*c],cwd=rows[w]['directory'],env=clean,check=True,capture_output=True)
        f=cnt.read_text().split(); h=hashlib.sha256(o.read_bytes()).hexdigest(); o.unlink(); cnt.unlink()
    finally:
        with lock: free.append(s)
    rec=dict(clean=seen[0]<t0-2 and not others(),file=w,cc=n,round=k,ins=int(f[1]),cyc=int(f[2]),sha=h[:16])
    with lock, out.open('a') as fh: fh.write(json.dumps(rec)+'\n')
    return rec
jobs=[]; rng=random.Random(seed)
for k in range(rounds):
    for w in want:
        names=list(comp); rng.shuffle(names); jobs+=[(w,n,k) for n in names]
with ThreadPoolExecutor(int(os.environ.get('PAR','2'))) as x: list(x.map(one,jobs))
print('done',len(jobs))
