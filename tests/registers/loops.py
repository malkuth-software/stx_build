# Priroda's allocator by loops against greedy on generated loop nests.
#
# usage: loops.py CLANG OUT [functions] [seed]
#   CLANG  the private clang-23, or a wrapper that adds the resource
#          directory and the SDK
#   OUT    a fresh directory
#
# Every generated function is a nest of two or three loops under register
# pressure. Values are carried around each loop with several definitions
# joined at its header (a conditional assignment, a pow-like accumulator
# updated only on some iterations), others are live through an inner loop
# without being used in it, calls inside the loops clobber the caller-saved
# registers, and early exits leave one or several loops at once, so exit
# edges are critical and some leave more than one level. The functions are
# compiled under each version with LLVM's machine verifier after every pass,
# linked against one driver compiled by greedy, and run. Every version must
# print what greedy prints. The allocator's own counts are printed so a
# reader can see the pressure and the tiles were real; a spill-slot access
# inside a tile to a value owned outside it (inside) fails the test.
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


class Nest:
    def __init__(self,rng,ints,floats):
        self.rng=rng
        self.ints=ints
        self.floats=floats

    def v(self):
        return 'v'+str(self.rng.randrange(self.ints))

    def x(self):
        return 'x'+str(self.rng.randrange(self.floats))

    def statement(self,counter,depth):
        rng=self.rng
        r=rng.random()
        if r<0.22:
            return self.v()+'='+self.v()+rng.choice('+^-|&')+self.v()+';'
        if r<0.34:
            # Several definitions joined at the next header.
            a=self.v()
            return ('if ('+self.v()+'&'+str(1<<rng.randint(0,5))+') '+a+'='+self.v()+'+(uint64_t)'+counter+
                    '; else '+a+'^='+self.v()+'*'+str(rng.randint(3,31))+'u;')
        if r<0.44:
            # A pow-like accumulator: changed only on some iterations.
            a=self.v()
            b=self.v()
            return 'if (('+self.v()+'>>'+str(rng.randint(0,9))+')&1) '+a+'*='+b+'|1u; '+b+'+='+b+'>>3;'
        if r<0.54:
            return self.v()+'^=ext('+self.v()+','+self.v()+'+(uint64_t)'+counter+');'
        if r<0.60:
            return self.x()+'=fext('+self.x()+')+'+self.x()+'*0.5;'
        if r<0.70:
            a,b,c=rng.sample(range(self.ints),3)
            return '{ uint64_t t=v'+str(a)+'; v'+str(a)+'=v'+str(b)+'; v'+str(b)+'=v'+str(c)+'; v'+str(c)+'=t; }'
        if r<0.76 and depth>0:
            # Leaves every loop at once: an exit edge of several levels.
            return 'if (('+self.v()+'&1023)==' +str(rng.randint(0,1023))+') goto done;'
        if r<0.82 and depth>0:
            return 'if (('+self.v()+'&255)=='+str(rng.randint(0,255))+') break;'
        if r<0.88:
            return self.x()+'=(double)(int32_t)('+self.v()+'&0xffff)*'+self.x()+';'
        return self.v()+'+='+self.v()+'*(uint64_t)'+counter+';'

    def block(self,counter,depth,count,indent):
        lines=[]
        for _ in range(count):
            lines.append(indent+self.statement(counter,depth))
        return lines


def function(rng,k):
    ints=rng.randint(24,34)
    floats=rng.randint(6,12)
    nest=Nest(rng,ints,floats)
    out=['__attribute__((noinline)) uint64_t f'+str(k)+'(uint64_t a,uint64_t b,uint32_t c,double d,const uint64_t* p,int n) {']
    for i in range(ints):
        out.append('  uint64_t v'+str(i)+'=p['+str(i%16)+']*'+str(rng.randint(3,99))+'u+(a>>'+str(i%13)+')+(b<<'+str(i%7)+')+c;')
    for i in range(floats):
        out.append('  double x'+str(i)+'=d*'+str(rng.randint(1,9))+'.5+'+str(i)+';')
    depth=rng.choice([2,2,3])
    out.append('  for (int i=0;i<n;++i) {')
    out+=nest.block('i',0,rng.randint(3,8),'    ')
    out.append('    for (int j=0;j<(int)(v'+str(rng.randrange(ints))+'&7)+n/2;++j) {')
    out+=nest.block('j',1,rng.randint(4,10),'      ')
    if depth==3:
        out.append('      for (int m=0;m<(int)(v'+str(rng.randrange(ints))+'&3)+2;++m) {')
        out+=nest.block('m',2,rng.randint(3,8),'        ')
        out.append('      }')
        out+=nest.block('j',1,rng.randint(1,4),'      ')
    out.append('    }')
    out+=nest.block('i',0,rng.randint(2,6),'    ')
    out.append('  }')
    out.append(' done:;')
    mix=' ^ '.join('(v'+str(i)+'*'+str(2*i+3)+'u)' for i in range(ints))
    fmix=' ^ '.join('bits(x'+str(i)+')' for i in range(floats))
    out.append('  return ('+mix+') + ('+fmix+');')
    out.append('}')
    return '\n'.join(out)


VERSIONS={'greedy':{},'own':dict(STX_REGISTERS='own'),'loops':dict(STX_REGISTERS='loops'),
          'slide-greedy':dict(STX_READY='live'),'slide-loops':dict(STX_READY='live',STX_REGISTERS='loops'),
          'budget':dict(STX_REGISTERS='budget'),'slide-budget':dict(STX_READY='live',STX_REGISTERS='budget'),
          'price':dict(STX_REGISTERS='price')}


def counts(stderr):
    found={}
    for line in stderr.splitlines():
        if not line.startswith('STX-REGISTERS '):
            continue
        t=line.split()
        for key,value in zip(t[1::2],t[2::2]):
            found[key]=found.get(key,0)+int(value)
    return found


def main():
    clang=sys.argv[1]
    out=Path(sys.argv[2])
    out.mkdir(parents=True,exist_ok=False)
    count=int(sys.argv[3]) if len(sys.argv)>3 else 40
    seed=int(sys.argv[4]) if len(sys.argv)>4 else 29
    rng=random.Random(seed)
    bodies=[]
    for k in range(count):
        bodies.append(function(rng,k))
    (out/'f.c').write_text(HEAD+'\n\n'.join(bodies)+'\n')
    calls=[]
    protos=[]
    for k in range(count):
        calls.append('  printf("%d %llu\\n",'+str(k)+',(unsigned long long)f'+str(k)+'(0x1234567u*'+str(k+1)+',0xfeedbeefull^'+str(k)+
                     ','+str(k*77)+','+str(k)+'.25,p,'+str(6+k%7)+'));')
        protos.append('uint64_t f'+str(k)+'(uint64_t,uint64_t,uint32_t,double,const uint64_t*,int);')
    (out/'main.c').write_text(DRIVER+'\n'.join(protos)+'\nint main(void){ uint64_t p[16]; for(int i=0;i<16;++i) p[i]=0x9E3779B97F4A7C15ull*(i+1);\n'
                              +'\n'.join(calls)+'\n  return 0; }\n')
    base={}
    for key,value in os.environ.items():
        if not key.startswith('STX_'):
            base[key]=value
    subprocess.run([clang,'-O2','-c',out/'main.c','-o',out/'main.o'],env=base,check=True)
    printed={}
    failed=False
    for name,extra in VERSIONS.items():
        env=dict(base,STX_REGISTERS_STATS='1',**extra)
        p=subprocess.run([clang,'-O2','-c',out/'f.c','-o',out/(name+'.o'),'-mllvm','-verify-machineinstrs'],env=env,
                         capture_output=True,text=True)
        if p.returncode:
            sys.exit(name+': compile failed\n'+p.stderr[-3000:])
        c=counts(p.stderr)
        if c:
            keys=['functions','handled','abandoned','evicted','split','spilled','tiles','flattened','edges','entry_unsplit',
                  'pieces','through','edge_copies','inside','left_lanes']
            shown=[]
            for key in keys:
                if key in c:
                    shown.append(key+' '+str(c[key]))
            print(name,' '.join(shown))
            if c.get('inside',0)!=0:
                print(name,'INSIDE IS NOT ZERO')
                failed=True
        subprocess.run([clang,out/(name+'.o'),out/'main.o','-o',out/name],env=base,check=True)
        printed[name]=subprocess.run([out/name],capture_output=True,text=True,check=True).stdout
        (out/(name+'.txt')).write_text(printed[name])
    for name in printed:
        same=printed[name]==printed['greedy']
        print(name,'prints what greedy prints' if same else 'DIFFERS FROM GREEDY')
        if not same:
            failed=True
    sys.exit(1 if failed else 0)


if __name__=='__main__':
    main()
