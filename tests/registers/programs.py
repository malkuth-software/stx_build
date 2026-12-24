# Priroda's register assignment against greedy on generated programs.
#
# usage: programs.py CLANG OUT [functions] [seed]
#   CLANG  the private clang-23, or a wrapper that adds the resource
#          directory and the SDK
#   OUT    a fresh directory
#
# Every generated function keeps more values live than Arm64 has registers,
# across calls that clobber the caller-saved ones, through loops whose
# carried values rotate (copies), with 32-, 16- and 8-bit views of 64-bit
# values (sub-registers) and doubles beside them. The functions are compiled
# once per allocator and order with LLVM's machine verifier after every pass,
# linked against one driver compiled by greedy, and run. Every version must
# print what greedy prints. The allocator's own counts are printed so a
# reader can see the pressure was real: values given up, split and spilled.
import os,random,subprocess,sys
from pathlib import Path

HEAD='''#include <stdint.h>
#include <string.h>
uint64_t ext(uint64_t a,uint64_t b);
double fext(double a);
static inline uint64_t bits(double x){uint64_t u;memcpy(&u,&x,8);return u;}
'''

DRIVER='''#include <stdint.h>
#include <stdio.h>
__attribute__((noinline)) uint64_t ext(uint64_t a,uint64_t b){return (a*0x9E3779B97F4A7C15ull)^(b>>7)^(b<<3);}
__attribute__((noinline)) double fext(double a){return a*0.75+1.25;}
'''


class Writer:
    def __init__(self,rng,ints,floats):
        self.rng=rng; self.ints=ints; self.floats=floats
    def v(self): return f'v{self.rng.randrange(self.ints)}'
    def x(self): return f'x{self.rng.randrange(self.floats)}'
    def statement(self):
        rng=self.rng; v=self.v; x=self.x; r=rng.random()
        if r<0.30: return f'    {v()}={v()}{rng.choice("+^-|&")}{v()};'
        if r<0.40: return f'    {v()}^={v()}*{rng.randint(3,31)}u+(uint64_t)i;'
        if r<0.50:
            # Sub-registers: a 32-bit view, a sign extension, narrow types.
            return (f'    w+=(uint32_t)({v()}>>{rng.randint(1,31)}); {v()}+=(uint64_t)(int64_t)(int32_t)w;\n'
                    f'    h^=(uint16_t){v()}; q+=(uint8_t)(h>>3); {v()}^=(uint64_t)q<<{rng.randint(0,40)};')
        if r<0.62: return f'    {v()}^=ext({v()},{v()});'
        if r<0.70: return f'    {x()}=fext({x()})+{x()}*0.5;'
        if r<0.78:
            # Carried values rotate: the loop's copies.
            a,b,c=rng.sample(range(self.ints),3)
            return f'    {{ uint64_t t=v{a}; v{a}=v{b}; v{b}=v{c}; v{c}=t; }}'
        if r<0.88: return f'    if ({v()}&{1<<rng.randint(0,5)}) {v()}+={v()}; else {v()}^={v()}+ext({v()},(uint64_t)i);'
        if r<0.94: return f'    for (int j=0;j<(int)({v()}&3);++j) {{ {v()}+={v()}*(uint64_t)j; {x()}+={x()}; }}'
        return f'    {x()}=(double)(int32_t)({v()}&0xffff)*{x()};'


def function(rng,k):
    ints=rng.randint(22,34)
    floats=rng.randint(6,14)
    out=[f'__attribute__((noinline)) uint64_t f{k}(uint64_t a,uint64_t b,uint32_t c,double d,const uint64_t* p,int n) {{']
    for i in range(ints):
        out.append(f'  uint64_t v{i}=p[{i%16}]*{rng.randint(3,99)}u+(a>>{i%13})+(b<<{i%7})+c;')
    for i in range(floats):
        out.append(f'  double x{i}=d*{rng.randint(1,9)}.5+{i};')
    out.append('  uint32_t w=c; uint16_t h=(uint16_t)a; uint8_t q=(uint8_t)b;')
    out.append('  for (int i=0;i<n;++i) {')
    writer=Writer(rng,ints,floats)
    for _ in range(rng.randint(18,34)): out.append(writer.statement())
    out.append('  }')
    mix=' ^ '.join(f'(v{i}*{2*i+3}u)' for i in range(ints))
    fmix=' ^ '.join(f'bits(x{i})' for i in range(floats))
    out.append(f'  return ({mix}) + ({fmix}) + w + h + q;')
    out.append('}')
    return '\n'.join(out)


VERSIONS={'greedy':{},'own':dict(STX_REGISTERS='own'),
          'own-distance':dict(STX_REGISTERS='own',STX_REGISTERS_EVICT='distance'),
          'slide-greedy':dict(STX_READY='live'),'slide-own':dict(STX_READY='live',STX_REGISTERS='own'),
          'loops':dict(STX_REGISTERS='loops'),'slide-loops':dict(STX_READY='live',STX_REGISTERS='loops'),
          'budget':dict(STX_REGISTERS='budget'),'slide-budget':dict(STX_READY='live',STX_REGISTERS='budget'),
          'price':dict(STX_REGISTERS='price')}


def main():
    clang=sys.argv[1]; out=Path(sys.argv[2]); out.mkdir(parents=True,exist_ok=False)
    count=int(sys.argv[3]) if len(sys.argv)>3 else 40
    seed=int(sys.argv[4]) if len(sys.argv)>4 else 23
    rng=random.Random(seed)
    (out/'f.c').write_text(HEAD+'\n\n'.join(function(rng,k) for k in range(count))+'\n')
    calls='\n'.join(f'  printf("%d %llu\\n",{k},(unsigned long long)f{k}(0x1234567u*{k+1},0xfeedbeefull^{k},{k*77},{k}.25,p,{20+k%9}));'
                    for k in range(count))
    protos='\n'.join(f'uint64_t f{k}(uint64_t,uint64_t,uint32_t,double,const uint64_t*,int);' for k in range(count))
    (out/'main.c').write_text(DRIVER+protos+'\nint main(void){ uint64_t p[16]; for(int i=0;i<16;++i) p[i]=0x9E3779B97F4A7C15ull*(i+1);\n'
                              +calls+'\n  return 0; }\n')
    base={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
    subprocess.run([clang,'-O2','-c',out/'main.c','-o',out/'main.o'],env=base,check=True)
    printed={}
    for name,env in VERSIONS.items():
        e=dict(base,STX_REGISTERS_STATS='1',**env)
        p=subprocess.run([clang,'-O2','-c',out/'f.c','-o',out/(name+'.o'),'-mllvm','-verify-machineinstrs'],env=e,
                         capture_output=True,text=True)
        if p.returncode: sys.exit(f'{name}: compile failed\n'+p.stderr[-3000:])
        for line in p.stderr.splitlines():
            if line.startswith('STX-REGISTERS '): print(name,line)
        subprocess.run([clang,out/(name+'.o'),out/'main.o','-o',out/name],env=base,check=True)
        printed[name]=subprocess.run([out/name],capture_output=True,text=True,check=True).stdout
        (out/(name+'.txt')).write_text(printed[name])
    bad=[n for n in printed if printed[n]!=printed['greedy']]
    for n in printed: print(n,'prints what greedy prints' if n not in bad else 'DIFFERS FROM GREEDY')
    sys.exit(1 if bad else 0)


if __name__=='__main__':
    main()
