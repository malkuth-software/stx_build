"""Functions with branches, for running before and after the scheduler.

The third pointer may be null, or point at a page that cannot be read, and
the divisor may be zero. Each is used only behind the test that makes it
safe. So a load or a division that rose without a proof stops the program.
"""
import random

HEAD='target triple = "aarch64-unknown-linux-gnu"\n'
WIDTHS=('i32','i64')


class Maker:
    def __init__(self,rng):
        self.rng=rng
        self.lines=[]
        self.count=0
        self.label='entry'
        self.guards=False
        self.divides=False

    def fresh(self,kind='v'):
        self.count+=1
        return f'%{kind}{self.count}' if kind=='v' else f'{kind}{self.count}'

    def emit(self,text): self.lines.append('  '+text)

    def start(self,label):
        self.lines.append(label+':')
        self.label=label

    def value(self,scope):
        return self.rng.choice(scope[-9:]) if self.rng.random()<.9 else str(self.rng.randrange(1,64))

    def work(self,scope):
        rng=self.rng
        out=self.fresh()
        k=rng.random()
        if k<.42:
            base=rng.choice(['%p','%q','%local']+(['%g','%g'] if self.guards else []))
            where=self.fresh()
            self.emit(f'{where} = getelementptr i8, ptr {base}, i64 {8*rng.randrange(0,8)}')
            if rng.random()<.72:
                extra=rng.choice(('',', !noundef !0',', !range !1'))
                if '!range' in extra: # Only true behind the guard's own store.
                    self.emit(f'store i64 {rng.randrange(0,9)}, ptr {where}, align 8')
                self.emit(f'{out} = load i64, ptr {where}, align 8{extra}')
                scope.append(out)
            else: self.emit(f'store i64 {self.value(scope)}, ptr {where}, align 8')
        elif k<.47 and self.divides:
            self.emit(f'{out} = udiv i64 {self.value(scope)}, %d')
            scope.append(out)
        elif k<.5: self.emit('call void @touch(ptr %q)')
        else:
            op=rng.choice(('add','mul','xor','sub','and','or','add nsw','mul nuw nsw'))
            if ' ' in op: # Poison is allowed here only while nobody looks.
                small=self.fresh()
                self.emit(f'{small} = and i64 {self.value(scope)}, 4095')
                self.emit(f'{out} = {op} i64 {small}, {rng.randrange(1,99)}')
            else: self.emit(f'{out} = {op} i64 {self.value(scope)}, {self.value(scope)}')
            scope.append(out)

    def body(self,scope,depth):
        rng=self.rng
        for _ in range(rng.randrange(1,4)):
            for _ in range(rng.randrange(1,9)): self.work(scope)
            if depth: self.branch(scope,depth-1)

    def branch(self,scope,depth):
        rng=self.rng
        then,other,join=self.fresh('then'),self.fresh('else'),self.fresh('join')
        kind=rng.random()
        test=self.fresh()
        guards,divides=self.guards,self.divides
        first=self.label
        if kind<.3: self.emit(f'{test} = icmp ne ptr %g, null')
        elif kind<.45: self.emit(f'{test} = icmp ne i64 %d, 0')
        else: self.emit(f'{test} = icmp ult i64 {self.value(scope)}, {self.value(scope)}')
        weight=rng.choice(('',', !prof !2',', !prof !3'))
        both=rng.random()<.4
        self.emit(f'br i1 {test}, label %{then}, label %{other if both else join}{weight}')
        self.guards=guards or kind<.3
        self.divides=divides or .3<=kind<.45
        results=[]
        self.start(then)
        inner=list(scope)
        if rng.random()<.3:
            # Another name for a value from above, as LCSSA leaves behind.
            name=self.fresh()
            source=self.value(scope)
            self.emit(f'{name} = phi i64 [ {source}, %{first} ]')
            inner.append(name)
        self.body(inner,depth)
        leaves=rng.random()<.25
        if leaves: self.emit(f'ret i64 {inner[-1]}')
        else:
            results.append((inner[-1],self.label))
            self.emit(f'br label %{join}')
        self.guards,self.divides=guards,divides
        if both:
            self.start(other)
            inner=list(scope)
            self.body(inner,depth)
            results.append((inner[-1],self.label))
            self.emit(f'br label %{join}')
        else: results.append((scope[-1],first))
        self.start(join)
        out=self.fresh()
        self.emit(f'{out} = phi i64 '+', '.join(f'[ {v}, %{l} ]' for v,l in results))
        scope.append(out)


def module(seed,count):
    rng=random.Random(seed)
    parts=[HEAD,'''!0 = !{}
!1 = !{i64 0, i64 9}
!2 = !{!"branch_weights", i32 1, i32 2000}
!3 = !{!"branch_weights", i32 2000, i32 1}
define void @touch(ptr %p) nounwind noinline {
  %a = load i64, ptr %p, align 8
  %b = add i64 %a, 17
  store i64 %b, ptr %p, align 8
  ret void
}
''']
    names=[]
    for k in range(count):
        maker=Maker(rng)
        maker.start('entry')
        maker.emit('%local = alloca [8 x i64], align 8')
        for j in range(8):
            maker.emit(f'%s{j} = getelementptr i64, ptr %local, i64 {j}')
            maker.emit(f'store i64 %x, ptr %s{j}, align 8')
        scope=['%x','%y']
        maker.body(scope,rng.randrange(1,4))
        maker.emit(f'ret i64 {scope[-1]}')
        name=f'path{k}'
        names.append(name)
        # p is known to be readable everywhere. q is not, although it is.
        parts.append(f'define i64 @{name}(ptr nonnull align 8 dereferenceable(64) %p, ptr align 8 %q, '
                     f'ptr align 8 %g, i64 %x, i64 %y, i64 %d) nounwind {{\n'+'\n'.join(maker.lines)+'\n}\n')
    return names,''.join(parts)


def driver(names):
    args='(Word*,Word*,Word*,Word,Word,Word)'
    declare=''.join(f'extern "C" Word {n}{args} noexcept;\nextern "C" Word shaped_{n}{args} noexcept;\n' for n in names)
    return f'''#include <array>
#include <cstdint>
#include <cstdio>
using Word=std::uint64_t;
using Body=Word (*){args} noexcept;
{declare}
constexpr std::array<Body,{len(names)}> plain{{{','.join(names)}}};
constexpr std::array<Body,{len(names)}> shaped{{{','.join('shaped_'+n for n in names)}}};
'''+'''
Word state=1U;
Word next() {
    state=state*6364136223846793005ULL+1442695040888963407ULL;
    return state>>33U;
}
int main() {
    Word runs=0U;
    for (std::size_t f=0U;f<plain.size();++f) {
        for (Word k=0U;k<1024U;++k,++runs) {
            std::array<Word,32> first{};
            for (Word& w : first) w=next()%9U;
            std::array<Word,32> second=first;
            const Word x=k%3U?next():next()%4U;
            const Word y=k%5U?next():next()%4U;
            const Word d=k%4U?next()%100U+1U:0U;
            const std::size_t q=(k/4U)%3U*4U;
            const std::size_t g=16U+(k/8U)%2U*8U;
            const bool none=(k/2U)%2U;
            const Word a=plain[f](&first[4],&first[q],none?nullptr:&first[g],x,y,d);
            const Word b=shaped[f](&second[4],&second[q],none?nullptr:&second[g],x,y,d);
            if (a!=b || first!=second) {
                std::printf("path function %zu differs\\n",f);
                return 1;
            }
        }
    }
    std::printf("%llu runs through branches agree\\n",static_cast<unsigned long long>(runs));
    return 0;
}
'''
