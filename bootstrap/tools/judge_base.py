"""Judge compilers on the twelve Clang files: object bytes, then counts.

Run it with python3 -I: tools/concurrent.py would shadow the standard library.

usage: judge_base.py bytes  SPEC OUT.json
       judge_base.py count  SPEC OUT.jsonl ROUNDS SEED
       judge_base.py report OUT.jsonl BASE

SPEC is a JSON file:
  {"stock": BUILD, "measure": TOOL, "mine": TEXT,
   "compilers": {NAME: {"path": CLANG, "env": {VAR: VALUE}}}}
Every compiler compiles each file with the command from BUILD's compile
database (stock's, so every compiler gets the same input and flags), with
BUILD's resource directory. The environment is cleared of STX_ and CMAKE_
variables, then the compiler's own are added: switches belong to the
compiler under test and nothing else.

bytes compiles every file once per compiler and records the SHA-256 of
each object. count runs ROUNDS rounds under TOOL (retired instructions and
cycles of the compiler process); within a round every file is compiled by
every compiler in an order shuffled by SEED, two at a time. A job waits
while any compile that is not ours runs (a process line holding ninja,
clang or ld64 but not TEXT), and its record is marked unclean if one ran
during it. Take the measurement lock before count. report prints, per
compiler, the mean over rounds of the paired difference of the twelve-file
totals against BASE, with its standard error.
"""
import hashlib
import json
import os
from pathlib import Path
import random
import shlex
import statistics
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

FILES=['Lex/Lexer.cpp','Lex/PPExpressions.cpp','Basic/Diagnostic.cpp','Parse/ParseExpr.cpp','CodeGen/CGExpr.cpp',
       'Support/APInt.cpp','Analysis/ValueTracking.cpp','IR/Verifier.cpp','CodeGen/MachineScheduler.cpp',
       'AST/Decl.cpp','Sema/SemaStmt.cpp','MC/MCAssembler.cpp']


def load(spec):
    s=json.loads(Path(spec).read_text())
    build=Path(s['stock'])
    db=json.loads((build/'compile_commands.json').read_text())
    rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in FILES}
    clean={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CMAKE_'))}
    return s,build,rows,clean


def command(s,build,rows,w,name,out):
    r=rows[w]; c=shlex.split(r['command'])
    c[c.index('-o')+1]=str(out); c[0]=s['compilers'][name]['path']
    c[1:1]=['--driver-mode=g++','-resource-dir',str(build/'lib/clang/23')]
    return c,r['directory']


def environment(s,clean,name):
    e=dict(clean,**s['compilers'][name].get('env',{}))
    if 'STX_SHAPE_STATS' in e: Path(e['STX_SHAPE_STATS']).mkdir(parents=True,exist_ok=True)
    return e


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def bytes_(spec,out):
    s,build,rows,clean=load(spec)
    temp=Path(out).resolve().with_suffix('.d'); temp.mkdir(exist_ok=True)
    jobs=[(w,n) for w in FILES for n in s['compilers']]
    def one(job):
        w,n=job; o=temp/(w.replace('/','_')+'-'+n+'.o'); o.unlink(missing_ok=True)
        c,d=command(s,build,rows,w,n,o)
        subprocess.run(c,cwd=d,env=environment(s,clean,n),check=True,capture_output=True)
        h=sha(o); o.unlink(); return w,n,h
    with ThreadPoolExecutor(int(os.environ.get('PAR','4'))) as x: res=list(x.map(one,jobs))
    table={w:{n:h for ww,n,h in res if ww==w} for w in FILES}
    Path(out).write_text(json.dumps(table,indent=1)+'\n'); temp.rmdir()
    names=list(s['compilers'])
    for n in names:
        print(n,' '.join(f'{m}:{sum(table[w][n]==table[w][m] for w in FILES)}/12' for m in names if m!=n))


def count(spec,out,rounds,seed):
    s,build,rows,clean=load(spec)
    temp=Path(out).resolve().with_suffix('.d'); temp.mkdir(exist_ok=True)
    lock=threading.Lock(); free=[0,1,2,3]; seen=[0.0]
    def others():
        o=subprocess.run(['ps','-axo','command'],capture_output=True,text=True).stdout.splitlines()
        return [l for l in o if ('ninja' in l or 'clang' in l or 'ld64' in l) and s['mine'] not in l
                and '/opt/homebrew/' not in l and 'grep' not in l and not l.startswith('(')]
    def sampler():
        while True:
            if others(): seen[0]=time.time()
            time.sleep(1)
    threading.Thread(target=sampler,daemon=True).start()
    def one(job):
        w,n,k=job
        busy=others()
        while busy:
            with lock, (temp/'paused.log').open('a') as fh: fh.write(time.ctime()+' '+busy[0][:160]+'\n')
            time.sleep(60); busy=others()
        t0=time.time()
        with lock: slot=free.pop()
        try:
            o=temp/f'out-{slot}.o'; cnt=Path(str(o)+'.counter'); o.unlink(missing_ok=True); cnt.unlink(missing_ok=True)
            c,d=command(s,build,rows,w,n,o)
            subprocess.run([s['measure'],*c],cwd=d,env=environment(s,clean,n),check=True,capture_output=True)
            f=cnt.read_text().split(); h=sha(o)[:16]; o.unlink(); cnt.unlink()
        finally:
            with lock: free.append(slot)
        rec=dict(clean=seen[0]<t0-2 and not others(),file=w,cc=n,round=k,ins=int(f[1]),cyc=int(f[2]),sha=h)
        with lock, Path(out).open('a') as fh: fh.write(json.dumps(rec)+'\n')
        return rec
    jobs=[]; rng=random.Random(seed)
    for k in range(rounds):
        for w in FILES:
            names=list(s['compilers']); rng.shuffle(names); jobs+=[(w,n,k) for n in names]
    with ThreadPoolExecutor(int(os.environ.get('PAR','2'))) as x: list(x.map(one,jobs))
    print('done',len(jobs))


def report(out,base):
    rows=[json.loads(l) for l in open(out)]; total=len(rows); rows=[r for r in rows if r.get('clean',True)]
    print('records',total,'clean',len(rows))
    shas={}; T={}
    for r in rows:
        shas.setdefault(r['file'],set()).add(r['sha'])
        t=T.setdefault((r['cc'],r['round']),[0,0,0]); t[0]+=r['ins']; t[1]+=r['cyc']; t[2]+=1
    print('outputs identical across compilers:',all(len(v)==1 for v in shas.values()))
    nf=len(shas); ccs=sorted({c for c,_ in T}); ks=sorted({k for _,k in T})
    print('%-12s %9s %6s %9s %6s %s'%('compiler','instr%','se','cycles%','se','rounds'))
    for c in ccs:
        di=[]; dc=[]
        for k in ks:
            a=T.get((c,k)); b=T.get((base,k))
            if a and b and a[2]==nf and b[2]==nf: di.append(100*(a[0]/b[0]-1)); dc.append(100*(a[1]/b[1]-1))
        if len(di)<2: continue
        se=lambda v:statistics.stdev(v)/len(v)**.5
        print('%-12s %+9.3f %6.3f %+9.3f %6.3f %d'%(c,statistics.mean(di),se(di),statistics.mean(dc),se(dc),len(di)))


if __name__=='__main__':
    m=sys.argv[1]
    if m=='bytes': bytes_(sys.argv[2],sys.argv[3])
    elif m=='count': count(sys.argv[2],sys.argv[3],int(sys.argv[4]),int(sys.argv[5]))
    elif m=='report': report(sys.argv[2],sys.argv[3])
    else: raise SystemExit(__doc__)
