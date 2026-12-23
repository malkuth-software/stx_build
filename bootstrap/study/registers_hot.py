# Are the functions that save more callee-saved registers under Priroda's
# allocator hot? Samples stock Clang compiling the twelve files with macOS's
# sample tool, under the measurement lock, and reports each named
# function's share of the samples in which it is on top of the stack.
#
# usage: registers_hot.py STATIC_JSON [order]
#   STATIC_JSON  registers.py static output with that order under greedy
#                and under own (default order d)
import collections,json,os,re,shlex,shutil,subprocess,sys,time
from pathlib import Path
W=Path(os.environ['W']); S=Path(os.environ['STOCK'])
LOCK=Path('/Volumes/Storage/priroda/measure.lock')
OUT=W/'hot'; OUT.mkdir(exist_ok=True)
WANT=['Lex/Lexer.cpp','Lex/PPExpressions.cpp','Basic/Diagnostic.cpp','Parse/ParseExpr.cpp','CodeGen/CGExpr.cpp',
      'Support/APInt.cpp','Analysis/ValueTracking.cpp','IR/Verifier.cpp','CodeGen/MachineScheduler.cpp','AST/Decl.cpp',
      'Sema/SemaStmt.cpp','MC/MCAssembler.cpp']


def extra_saves(path,order):
    res=json.loads(Path(path).read_text())
    F={}
    for r in res:
        for n,f in r['functions'].items(): F[(r['order'],r['alloc'],n)]=f
    names=set()
    for (o,a,n),f in F.items():
        if (o,a)!=(order,'own') or f['who']!='own': continue
        g=F.get((order,'greedy',n))
        if g and set(f['csr'])-set(g['csr']): names.add(n)
    return names


def sample_all():
    db=json.loads((S/'compile_commands.json').read_text())
    rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in WANT}
    top=collections.Counter(); total=0
    for w in WANT:
        r=rows[w]; c=shlex.split(r['command']); o=OUT/'x.o'
        c[c.index('-o')+1]=str(o); c[0]=str(S/'bin/clang-23'); c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23'),'-fno-integrated-cc1']
        env={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
        p=subprocess.Popen(c,cwd=r['directory'],env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        # The driver starts cc1 as a child; sample the child.
        child=None
        for _ in range(200):
            q=subprocess.run(['pgrep','-P',str(p.pid)],capture_output=True,text=True).stdout.split()
            if q: child=q[0]; break
            time.sleep(0.01)
        report=OUT/(w.replace('/','_')+'.sample')
        if child: subprocess.run(['sample',child,'120','1','-file',str(report)],capture_output=True)
        p.wait()
        if not report.exists(): continue
        text=report.read_text(errors='replace')
        at=text.find('Sort by top of stack')
        for line in text[at:].splitlines()[1:]:
            m=re.match(r'\s+(.*?)\s+\(in [^)]*\)\s+.*?(\d+)\s*$',line)
            if not m: continue
            top[m.group(1)]+=int(m.group(2)); total+=int(m.group(2))
    return top,total


def saved():
    top=collections.Counter(); total=0
    for report in sorted(OUT.glob('*.sample')):
        text=report.read_text(errors='replace')
        at=text.find('Sort by top of stack')
        for line in text[at:].splitlines()[1:]:
            m=re.match(r'\s+(.*?)\s+\(in [^)]*\)\s+.*?(\d+)\s*$',line)
            if not m: continue
            top[m.group(1)]+=int(m.group(2)); total+=int(m.group(2))
    return top,total


def main():
    names=extra_saves(sys.argv[1],sys.argv[2] if len(sys.argv)>2 else 'd')
    demangled=dict(zip(names,subprocess.run(['llvm-cxxfilt'],input='\n'.join(names),capture_output=True,text=True).stdout.splitlines()))
    if '--saved' in sys.argv:
        top,total=saved()
        report(names,demangled,top,total)
        return
    while True:
        try:
            LOCK.mkdir(); break
        except FileExistsError:
            time.sleep(60)
    (LOCK/'holder').write_text(f'{W} registers_hot.py, started {time.strftime("%F %T %Z")}\n')
    try:
        top,total=sample_all()
    finally:
        shutil.rmtree(LOCK,ignore_errors=True)
    report(names,demangled,top,total)


def report(names,demangled,top,total):
    found=[]
    for n,d in demangled.items():
        hits=top.get(d,0)
        found.append((hits,d[:110]))
    found.sort(reverse=True)
    print(f'samples on top of the stack: {total}; functions that save more callee-saved registers: {len(names)}')
    print(f'their share: {sum(h for h,_ in found)} samples ({100.0*sum(h for h,_ in found)/max(1,total):.3f}%)')
    for h,d in found[:15]: print(f'  {h:7} {100.0*h/max(1,total):6.3f}%  {d}')


if __name__=='__main__':
    main()
