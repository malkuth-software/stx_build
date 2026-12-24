# Copies that Priroda's allocator may and may not merge.
#
# usage: merges.py LLC CLANG OUT [functions] [seed]
#   LLC    the private llc (compiler.py --llc)
#   CLANG  the private clang-23, or a wrapper that adds the resource
#          directory and the SDK, to link the driver
#   OUT    a fresh directory
#
# Each generated function is machine code as the allocator receives it:
# after the machine scheduler, out of SSA, with copies between virtual
# registers. Some copies keep their source live with the same value (a
# merge is right), some have the source written again while the copy is
# still read (a merge would be wrong: the two sides hold different values
# where both are live). llc runs from the allocator onwards with the machine
# verifier after every pass; the program runs and every function must
# return what the same arithmetic gives in Python. The allocator must also
# report at least as many merges refused for different values as there are
# wrong ones; the third version, which merges nothing, must report none.
import os,random,subprocess,sys
from pathlib import Path

MASK=(1<<64)-1


def op_value(name,a,b):
    if name=='ADDXrr': return (a+b)&MASK
    if name=='SUBXrr': return (a-b)&MASK
    return (a*b)&MASK


class Function:
    def __init__(self,rng,k):
        self.rng=rng
        self.lines=['    liveins: $x0, $x1','    %0:gpr64 = COPY $x0','    %1:gpr64 = COPY $x1']
        self.args=((0x123456789abcdef1*(k+3))&MASK,0x0fedcba987654321^(k*977))
        self.vals={0:self.args[0],1:self.args[1]}
        self.regs=[0,1]
        self.next=2
        self.wrong=0

    def fresh(self):
        r=self.next
        self.next+=1
        return r

    def emit(self,name,dst,a,b):
        if name=='MADDXrrr': self.lines.append(f'    %{dst}:gpr64 = MADDXrrr %{a}, %{b}, $xzr')
        else: self.lines.append(f'    %{dst}:gpr64 = {name} %{a}, %{b}')
        self.vals[dst]=op_value(name,self.vals[a],self.vals[b])

    def build(self):
        rng=self.rng
        for _ in range(rng.randint(6,14)):
            r=rng.random()
            if r<0.45:
                d=self.fresh()
                self.emit(rng.choice(['ADDXrr','SUBXrr','MADDXrrr']),d,rng.choice(self.regs),rng.choice(self.regs))
                self.regs.append(d)
                continue
            s=rng.choice(self.regs)
            c=self.fresh()
            self.lines.append(f'    %{c}:gpr64 = COPY %{s}')
            self.vals[c]=self.vals[s]
            other=rng.choice(self.regs)
            if r<0.75:
                # The source is written again while the copy is still read.
                self.emit(rng.choice(['ADDXrr','SUBXrr']),s,s,other)
                self.wrong+=1
            else:
                # The source is read again with the same value.
                d=self.fresh()
                self.emit('ADDXrr',d,s,other)
                self.regs.append(d)
            t=self.fresh()
            self.emit('SUBXrr',t,c,s)
            self.regs+= [t,c]
        acc=self.regs[0]
        for reg in self.regs[1:]:
            d=self.fresh()
            self.emit('ADDXrr',d,acc,reg)
            acc=d
        self.lines.append(f'    $x0 = COPY %{acc}')
        self.lines.append('    RET_ReallyLR implicit $x0')
        return self.vals[acc]


def main():
    llc,clang,out=sys.argv[1],sys.argv[2],Path(sys.argv[3])
    out.mkdir(parents=True,exist_ok=False)
    count=int(sys.argv[4]) if len(sys.argv)>4 else 60
    seed=int(sys.argv[5]) if len(sys.argv)>5 else 7
    rng=random.Random(seed)
    ir=['target triple = "arm64-apple-macosx14.0.0"']
    bodies=[]
    checks=[]
    wrong=0
    for k in range(count):
        f=Function(rng,k)
        expected=f.build()
        wrong+=f.wrong
        ir.append(f'define i64 @m{k}(i64 %a, i64 %b) {{')
        ir.append('  ret i64 0')
        ir.append('}')
        body='\n'.join(f.lines)
        bodies.append(f"---\nname: m{k}\ntracksRegLiveness: true\nisSSA: false\nnoPhis: true\n"
                      f"liveins:\n  - {{ reg: '$x0' }}\n  - {{ reg: '$x1' }}\nbody: |\n  bb.0:\n{body}\n...")
        checks.append((k,f.args,expected))
    mir='--- |\n'+'\n'.join('  '+l for l in ir)+'\n...\n'+'\n'.join(bodies)+'\n'
    (out/'m.mir').write_text(mir)
    protos='\n'.join(f'unsigned long long m{k}(unsigned long long,unsigned long long);' for k in range(count))
    calls='\n'.join(f'  if (m{k}({a}ull,{b}ull)!={e}ull) {{ printf("m{k} wrong\\n"); bad=1; }}' for k,(a,b),e in checks)
    (out/'main.c').write_text('#include <stdio.h>\n'+protos+'\nint main(void){ int bad=0;\n'+calls+
                              '\n  printf(bad?"FAIL\\n":"ok\\n"); return bad; }\n')
    base={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
    failed=False
    for name,env,start in (('greedy',{},'greedy'),('own',dict(STX_REGISTERS='own',STX_REGISTERS_STATS='1'),'priroda-regalloc'),
                           ('loops',dict(STX_REGISTERS='loops',STX_REGISTERS_STATS='1'),'priroda-regalloc'),
                           ('budget',dict(STX_REGISTERS='budget',STX_REGISTERS_STATS='1'),'priroda-regalloc')):
        p=subprocess.run([llc,'-mtriple=arm64-apple-macosx14.0.0','-O2','-verify-machineinstrs',f'-start-before={start}',
                          '-filetype=obj',str(out/'m.mir'),'-o',str(out/(name+'.o'))],env=dict(base,**env),capture_output=True,text=True)
        if p.returncode: sys.exit(f'{name}: llc failed\n'+p.stderr[-3000:])
        if name!='greedy':
            stats=[l for l in p.stderr.splitlines() if l.startswith('STX-REGISTERS ')]
            if not stats: sys.exit('no allocator counts')
            t=stats[0].split()
            counts=dict(zip(t[1::2],(int(x) for x in t[2::2])))
            print(name,f"copies that must not merge {wrong}; refused for different values {counts['refused_value']};"
                  f" merged {counts['merged']}; functions {counts['functions']} handled {counts['handled']}")
            # The third version merges nothing (a function it leaves to greedy
            # must reach greedy unchanged): no merge can then be wrong.
            if name=='budget':
                if counts['merged']: failed=True
            elif counts['refused_value']<wrong: failed=True
        subprocess.run([clang,'-O1',str(out/'main.c'),str(out/(name+'.o')),'-o',str(out/name)],env=base,check=True)
        r=subprocess.run([str(out/name)],capture_output=True,text=True)
        print(name,(r.stdout.strip().splitlines() or ['no output'])[-1])
        failed=failed or r.returncode!=0
    sys.exit(1 if failed else 0)


if __name__=='__main__':
    main()
