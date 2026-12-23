# Where the machine stage's order leaves copies that LLVM's order does not:
# one function, LLVM's machine code after the scheduler and after the
# rewrite, under two versions, block by block.
#
# usage: registers_trace.py FILE FUNCTION [versions]
#   FILE      a Clang source as in registers.py (Analysis/ValueTracking.cpp)
#   FUNCTION  the mangled name
#   versions  two names from registers.py ORDER (default off,c), greedy
#             allocating
# Prints each block whose copies after the rewrite differ, with the two
# scheduled orders side by side.
import collections,os,re,subprocess,sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
import registers as R


def dumps(w,function,order):
    out=R.OUT/f'trace-{order}.o'
    c,d=R.command(w,out,['-mllvm','-print-after=machine-scheduler','-mllvm','-print-after=virtregrewriter',
                         '-mllvm',f'-filter-print-funcs={function}'])
    p=subprocess.run(['nice',*c],cwd=d,env=R.environment(order,'greedy',False,f'trace-{order}'),capture_output=True,text=True)
    if p.returncode: raise RuntimeError(p.stderr[-3000:])
    sections={}; current=None
    for line in p.stderr.splitlines():
        if line.startswith('# *** IR Dump After'):
            current='scheduled' if 'machine-scheduler' in line else 'rewritten' if 'virtregrewriter' in line else None
            if current: sections[current]=[]
            continue
        if current: sections[current].append(line)
    return sections


def blocks(lines):
    out=collections.OrderedDict(); name=None
    for line in lines:
        # Lines may begin with a slot index such as 42560B.
        line=re.sub(r'^\d+[A-Za-z]?\t','',line)
        m=re.match(r'^\s*(bb\.\d+)',line)
        if m:
            name=m.group(1); out[name]=[]; continue
        s=line.strip()
        if name and s and not s.startswith(('successors','liveins','predecessors',';','#')):
            out[name].append(s)
    return out


def short(ins):
    ins=re.sub(r'debug-location !\d+','',ins)
    return ins[:70]


def main():
    w,function=sys.argv[1],sys.argv[2]
    a,b=(sys.argv[3].split(',') if len(sys.argv)>3 else ['off','c'])
    A=dumps(w,function,a); B=dumps(w,function,b)
    ra=blocks(A['rewritten']); rb=blocks(B['rewritten']); sa=blocks(A['scheduled']); sb=blocks(B['scheduled'])
    copies=lambda xs:sum(1 for x in xs if ' = COPY ' in x)
    total_a=sum(copies(v) for v in ra.values()); total_b=sum(copies(v) for v in rb.values())
    print(f'{function}: copies after the rewrite {a} {total_a}, {b} {total_b}')
    shown=0
    for name in ra:
        ca=copies(ra[name]); cb=copies(rb.get(name,[]))
        if ca==cb: continue
        print(f'\n{name}: copies {a} {ca}, {b} {cb}')
        left=sa.get(name,[]); right=sb.get(name,[])
        for k in range(max(len(left),len(right))):
            l=short(left[k]) if k<len(left) else ''; r=short(right[k]) if k<len(right) else ''
            print(f'  {l:72} | {r}')
        shown+=1
        if shown>=6: break


if __name__=='__main__':
    main()
