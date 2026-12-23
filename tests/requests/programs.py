# Loads sent up to where their address is known, against the same program
# without them, on generated programs.
#
# usage: programs.py CLANG INDEX OUT [functions] [seed]
#   CLANG  the private clang-23, or a wrapper that adds the resource
#          directory and the SDK
#   INDEX  a nested-cost table (STX_NESTED), which the IR stage requires
#   OUT    a fresh directory
#
# Every generated function reads through pointers whose addresses are known
# long before the reads: arguments, offsets from them, induction variables
# and values loaded earlier. Between the place an address is known and the
# read come diamonds of branches, stores that cannot touch what is read
# (restrict) and stores that may (a second pointer that can be the first,
# and writes through the read pointer itself at an index known only at run
# time), calls that write nothing, calls of known size inside the file, one
# of which may stop the program, and calls that may write anything. Some
# pointers are proved dereferenceable ([static N], a frame array) and some are not, and some
# reads sit behind a test that the pointer is null. The driver passes
# aliasing and non-aliasing pointers and null ones. Each function is compiled
# by stock (no switch), by d (demands with the live machine order) and by d
# with STX_REQUESTS=on, with LLVM's machine verifier after every pass,
# linked against one driver, and run. Every version must print what stock
# prints, and the requests version must have moved loads across blocks or
# calls, so that the test exercised what it is meant to.
import json,os,random,subprocess,sys
from pathlib import Path

HEAD='''#include <stdint.h>
#include <stddef.h>
uint64_t ext(uint64_t a,uint64_t b);
uint64_t mix(uint64_t a,uint64_t b) __attribute__((const));
void touch(uint64_t* q,uint64_t v);
struct node { uint64_t key; struct node* next; uint64_t pad[6]; uint64_t tail; };
// Calls of known size: one that always returns and touches no memory, one
// that may stop the program, so that a load above it needs a proof.
static __attribute__((noinline)) uint64_t near_(uint64_t a,uint64_t b){return (a^(b*0xff51afd7ed558ccdull))+(a>>11);}
static __attribute__((noinline)) uint64_t checked(uint64_t a){if (a==0x123456789abcdefull) __builtin_trap(); return a*3u+1;}
'''

DRIVER='''#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
struct node { uint64_t key; struct node* next; uint64_t pad[6]; uint64_t tail; };
__attribute__((noinline)) uint64_t ext(uint64_t a,uint64_t b){return (a*0x9E3779B97F4A7C15ull)^(b>>7)^(b<<3);}
__attribute__((noinline,const)) uint64_t mix(uint64_t a,uint64_t b){return (a^(b*0xff51afd7ed558ccdull))+(a>>11);}
__attribute__((noinline)) void touch(uint64_t* q,uint64_t v){q[(v>>3)&15]+=v;}
'''


class Writer:
    # p: read, dereferenceable, may be written through q or itself.
    # r: read, not proved dereferenceable. o: restrict output. q: may be p.
    def __init__(self,rng,values):
        self.rng=rng; self.values=values
    def v(self): return f'v{self.rng.randrange(self.values)}'
    def index(self):
        rng=self.rng
        return rng.choice([f'{rng.randrange(32)}',f'(i&31)',f'(({self.v()})&31)',f'((i+{rng.randrange(8)})&31)'])
    def statement(self,depth=0):
        rng=self.rng; v=self.v; r=rng.random()
        if r<0.16: return f'    {v()}+=p[{self.index()}]*{rng.randint(3,31)}u;'
        if r<0.24: return f'    {v()}^=r[{rng.randrange(16)}]+{v()};'
        if r<0.32: return f'    o[{self.index()}]={v()}+{v()};'
        if r<0.38: return f'    q[{self.index()}]^={v()};'
        if r<0.42: return f'    p[(({v()})>>5)&31]+={v()};'
        if r<0.48: return f'    {v()}=mix({v()},{v()});'
        if r<0.52: return f'    {v()}^=ext({v()},(uint64_t)i);'
        if r<0.56: return f'    {v()}=near_({v()},{v()})+checked({v()});'
        if r<0.62:
            # A read whose address was known before a call of known size.
            return (f'    {{ uint64_t t={v()}*3u; {v()}=checked(t)+near_({v()},t); '
                    f'{v()}+={rng.choice(["p","r","loc"])}[{rng.randrange(16)}]+t; }}')
        if r<0.55: return f'    touch(o,{v()});'
        if r<0.60: return f'    if (n_) {v()}+=n_->tail+n_->key; else {v()}^=1;'
        if r<0.64: return f'    if (n_ && n_->next) {v()}+=n_->next->key;'
        if r<0.76 and depth<2:
            a=[self.statement(depth+1) for _ in range(rng.randint(1,3))]
            b=[self.statement(depth+1) for _ in range(rng.randint(0,3))]
            return (f'    if (({v()}>>{rng.randint(0,9)})&1) {{\n'+'\n'.join(a)+'\n    } else {\n'+'\n'.join(b)+'\n    }')
        return f'    {v()}={v()}*{rng.randint(3,99)}u+{v()};'


def function(rng,k):
    values=rng.randint(6,14)
    out=[f'__attribute__((noinline)) uint64_t f{k}(uint64_t p[static 32],const uint64_t* r,uint64_t* restrict o,'
         f'uint64_t* q,const struct node* n_,uint64_t a,int n) {{']
    for i in range(values):
        out.append(f'  uint64_t v{i}=a*{rng.randint(3,99)}u+{i};')
    out.append('  int i=n&7;')
    # A frame array whose address escapes: calls that write nothing leave it
    # alone, and LLVM can prove a read of it cannot fault anywhere.
    out.append('  uint64_t loc[16]; for (int j=0;j<16;++j) loc[j]=a+(uint64_t)j; touch(loc,a);')
    writer=Writer(rng,values)
    for _ in range(rng.randint(3,8)): out.append(writer.statement())
    out.append('  for (int i=0;i<n;++i) {')
    for _ in range(rng.randint(8,20)): out.append(writer.statement())
    out.append('    if (n_) n_=n_->next;')
    out.append('  }')
    for _ in range(rng.randint(2,6)): out.append(writer.statement())
    mix=' ^ '.join(f'(v{i}*{2*i+3}u)' for i in range(values))
    out.append(f'  uint64_t s=0; for (int j=0;j<32;++j) s+=o[j]*(uint64_t)(j+1)+p[j];')
    out.append(f'  return ({mix})+s+loc[a&15];')
    out.append('}')
    return '\n'.join(out)


def driver(count):
    calls=[]
    for k in range(count):
        same='p' if k%3==0 else 'w'
        lst='&nodes[0]' if k%4 else 'NULL'
        calls.append(f'  reset(); printf("%d %llu\\n",{k},(unsigned long long)f{k}(p,r,o,{same},{lst},0x1234567u*{k+1},{9+k%13}));'
                     f' for(int i=0;i<32;++i) printf("%llu ",(unsigned long long)(p[i]^w[i])); printf("\\n");')
    protos='\n'.join(f'uint64_t f{k}(uint64_t*,const uint64_t*,uint64_t*,uint64_t*,const struct node*,uint64_t,int);'
                     for k in range(count))
    body='''uint64_t p[32],w[32],o[32],r[16]; struct node nodes[8];
static void reset(void){
  for(int i=0;i<32;++i){p[i]=0x9E3779B97F4A7C15ull*(i+1);w[i]=i*7u;o[i]=0;}
  for(int i=0;i<16;++i) r[i]=i*0x51u+3;
  for(int i=0;i<8;++i){nodes[i].key=i*13u+1;nodes[i].tail=i*5u;nodes[i].next=i<7?&nodes[i+1]:NULL;}
}
int main(void){
'''
    return DRIVER+protos+'\n'+body+'\n'.join(calls)+'\n  return 0; }\n'


def moved(stats):
    total={'moved':0,'moved_blocks':0,'moved_calls':0,'speculated':0,'loads':0}
    for unit in stats.glob('unit-*.json'):
        data=json.loads(unit.read_text())['requests']
        for key in total: total[key]+=data[key]
    return total


def main():
    clang=sys.argv[1]; index=sys.argv[2]; out=Path(sys.argv[3]); out.mkdir(parents=True,exist_ok=False)
    count=int(sys.argv[4]) if len(sys.argv)>4 else 40
    seed=int(sys.argv[5]) if len(sys.argv)>5 else 23
    rng=random.Random(seed)
    (out/'f.c').write_text(HEAD+'\n\n'.join(function(rng,k) for k in range(count))+'\n')
    (out/'main.c').write_text(driver(count))
    base={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
    subprocess.run([clang,'-O2','-c',out/'main.c','-o',out/'main.o'],env=base,check=True)
    shaped=dict(STX_SHAPING='demands',STX_READY='live',STX_NESTED=index)
    versions={'stock':{},'d':shaped,'requests':dict(shaped,STX_REQUESTS='on')}
    printed={}
    for name,extra in versions.items():
        stats=out/('stats-'+name)
        stats.mkdir()
        env=dict(base,**extra)
        if extra: env['STX_SHAPE_STATS']=str(stats)
        p=subprocess.run([clang,'-O2','-c',out/'f.c','-o',out/(name+'.o'),'-mllvm','-verify-machineinstrs'],env=env,
                         capture_output=True,text=True)
        if p.returncode: sys.exit(f'{name}: compile failed\n'+p.stderr[-3000:])
        if name=='requests':
            done=moved(stats)
            print(name,done)
            if not done['moved'] or not (done['moved_blocks'] or done['moved_calls']):
                sys.exit('requests: no load moved across a block or a call; the test exercised nothing')
        subprocess.run([clang,out/(name+'.o'),out/'main.o','-o',out/name],env=base,check=True)
        printed[name]=subprocess.run([out/name],capture_output=True,text=True,check=True).stdout
        (out/(name+'.txt')).write_text(printed[name])
    same=subprocess.run(['cmp','-s',out/'d.o',out/'requests.o']).returncode==0
    print('requests object','equals d' if same else 'differs from d')
    bad=[n for n in printed if printed[n]!=printed['stock']]
    for n in printed: print(n,'prints what stock prints' if n not in bad else 'DIFFERS FROM STOCK')
    sys.exit(1 if bad or same else 0)


if __name__=='__main__':
    main()
