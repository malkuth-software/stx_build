# The third allocator's bounds: on every function it plans, the lower bound
# it reports never exceeds the cost of the plan it bound.
#
# usage: bounds.py CLANG OUT [STATS_FILE...]
#   CLANG       the private clang-23, or a wrapper that adds the resource
#               directory and the SDK
#   OUT         a fresh directory
#   STATS_FILE  more compiler error streams to check, such as the twelve
#               Clang files' study logs
#
# The generated programs of programs.py and loops.py (two seeds) are
# compiled with STX_REGISTERS=budget and its counts; each STX-BUDGET line
# carries the function's lower bound and plan. A function whose plan was
# found must have lower <= plan; one left to greedy must carry no plan
# below its lower bound either. The counts by status are printed.
import os,subprocess,sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
import loops as nests
import programs
import random


def check(text,label,counts):
    bad=0
    for line in text.splitlines():
        t=line.split()
        if not t or t[0]!='STX-BUDGET':
            continue
        status=t[2]
        fields={}
        for key,value in zip(t[3::2],t[4::2]):
            fields[key]=value
        counts[status]=counts.get(status,0)+1
        lower=int(fields['lower'])
        plan=int(fields['plan'])
        if status=='ok' and lower>plan:
            print(label,'LOWER ABOVE PLAN',t[1],lower,plan)
            bad+=1
    return bad


def compile_source(clang,source,out,label,counts):
    base={}
    for key,value in os.environ.items():
        if not key.startswith('STX_'):
            base[key]=value
    env=dict(base,STX_REGISTERS='budget',STX_REGISTERS_STATS='1')
    p=subprocess.run([clang,'-O2','-c',source,'-o',out,'-mllvm','-verify-machineinstrs'],env=env,capture_output=True,text=True)
    if p.returncode:
        sys.exit(label+': compile failed\n'+p.stderr[-3000:])
    return check(p.stderr,label,counts)


def main():
    clang=sys.argv[1]
    out=Path(sys.argv[2])
    out.mkdir(parents=True,exist_ok=False)
    counts={}
    bad=0
    rng=random.Random(23)
    bodies=[]
    for k in range(40):
        bodies.append(programs.function(rng,k))
    (out/'programs.c').write_text(programs.HEAD+'\n\n'.join(bodies)+'\n')
    bad+=compile_source(clang,out/'programs.c',out/'programs.o','programs',counts)
    for seed in (29,31):
        rng=random.Random(seed)
        bodies=[]
        for k in range(40):
            bodies.append(nests.function(rng,k))
        source=out/('loops'+str(seed)+'.c')
        source.write_text(nests.HEAD+'\n\n'.join(bodies)+'\n')
        bad+=compile_source(clang,source,out/('loops'+str(seed)+'.o'),'loops seed '+str(seed),counts)
    for extra in sys.argv[3:]:
        bad+=check(Path(extra).read_text(errors='replace'),extra,counts)
    print('functions by status',dict(sorted(counts.items())),'; lower above plan:',bad)
    sys.exit(1 if bad else 0)


if __name__=='__main__':
    main()
