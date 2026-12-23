"""Straight-line functions over pointers that may or may not overlap.

`open` functions promise nothing about their pointers, so they are run on
every kind of overlap. `closed` functions state that their pointers are
disjoint, through noalias or through access types, and are run that way.
The same text is compiled twice: as written, and after the scheduler.
"""
import random

HEAD='''
target triple = "aarch64-unknown-linux-gnu"
!0 = !{!"root"}
!1 = !{!"int",!0,i64 0}
!2 = !{!"float",!0,i64 0}
!3 = !{!1,!1,i64 0}
!4 = !{!2,!2,i64 0}
define void @touch(ptr %p) nounwind noinline {
  %a = load i32, ptr %p, align 1
  %b = add i32 %a, 17
  store i32 %b, ptr %p, align 1
  ret void
}
'''
WIDTHS=('i8','i16','i32','i64')


def function(rng,number,closed):
    body=[]
    values={w:[] for w in WIDTHS}
    values['i64']=['%x','%y']
    count=0
    def fresh():
        nonlocal count
        count+=1
        return f'%v{count}'
    def value(width):
        if values[width] and rng.random()<.9: return rng.choice(values[width][-8:])
        return str(rng.randrange(1,100))
    typed=closed and rng.random()<.5
    # One ordered access leaves its whole machine region unpriced, so most
    # functions have none.
    ordered=rng.random()<.3
    for _ in range(rng.randrange(6,60)):
        kind=rng.random()
        if kind<.55:
            base=rng.choice('pqr')
            width=rng.choice(WIDTHS)
            tag=''
            if typed:
                width='i32'
                tag=', !tbaa '+('!3' if base=='p' else '!4')
            where=fresh()
            if rng.random()<.25:
                index=fresh()
                body.append(f'{index} = and i64 {value("i64")}, 7')
                body.append(f'{where} = getelementptr i8, ptr %{base}, i64 {index}')
            else:
                body.append(f'{where} = getelementptr i8, ptr %{base}, i64 {rng.randrange(0,24)}')
            special=''
            if ordered and rng.random()<.2: special='volatile '
            if rng.random()<.5:
                out=fresh()
                body.append(f'{out} = load {special}{width}, ptr {where}, align 1{tag}')
                values[width].append(out)
            else:
                body.append(f'store {special}{width} {value(width)}, ptr {where}, align 1{tag}')
        elif kind<.92:
            width=rng.choice(WIDTHS)
            out=fresh()
            op=rng.choice(('add','mul','xor','sub','and','or','shl'))
            other='3' if op=='shl' else value(width)
            body.append(f'{out} = {op} {width} {value(width)}, {other}')
            values[width].append(out)
        elif kind<.95:
            source=rng.choice([w for w in WIDTHS[:3]])
            out=fresh()
            body.append(f'{out} = zext {source} {value(source)} to i64')
            values['i64'].append(out)
        elif kind<.98: body.append(f'call void @touch(ptr %{rng.choice("pqr")})')
        elif ordered: body.append('fence seq_cst')
    result=values['i64'][-1]
    body.append(f'ret i64 {result}')
    mark=' noalias' if closed and not typed else ''
    args=f'ptr{mark} %p, ptr{mark} %q, ptr{mark} %r, i64 %x, i64 %y'
    name=('closed' if closed else 'open')+str(number)
    return name,f'define i64 @{name}({args}) nounwind {{\n  '+'\n  '.join(body)+'\n}\n'


def module(seed,count):
    rng=random.Random(seed)
    parts=[function(rng,k,k%4==3) for k in range(count)]
    # In typed functions q and r carry the same type, so nothing is said
    # about those two. The driver keeps all three apart in every closed one.
    return [name for name,_ in parts],HEAD+''.join(text for _,text in parts)


def driver(names):
    # Both versions start from the same bytes and must leave the same bytes.
    opens=[n for n in names if n.startswith('open')]
    closes=[n for n in names if n.startswith('closed')]
    table=lambda group,prefix: ','.join(prefix+n for n in group)
    declare=''.join(f'extern "C" std::uint64_t {n}(Byte*,Byte*,Byte*,std::uint64_t,std::uint64_t) noexcept;\n'
                    f'extern "C" std::uint64_t shaped_{n}(Byte*,Byte*,Byte*,std::uint64_t,std::uint64_t) noexcept;\n'
                    for n in names)
    return '''#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
using Byte=unsigned char;
using Body=std::uint64_t (*)(Byte*,Byte*,Byte*,std::uint64_t,std::uint64_t) noexcept;
'''+declare+f'''
constexpr std::array<Body,{len(opens)}> open_plain{{{table(opens,'')}}};
constexpr std::array<Body,{len(opens)}> open_shaped{{{table(opens,'shaped_')}}};
constexpr std::array<Body,{len(closes)}> closed_plain{{{table(closes,'')}}};
constexpr std::array<Body,{len(closes)}> closed_shaped{{{table(closes,'shaped_')}}};
'''+'''
std::uint64_t state=1U;
std::uint64_t next() {
    state=state*6364136223846793005ULL+1442695040888963407ULL;
    return state>>31U;
}
bool agree(const Body plain,const Body shaped,const std::size_t p,const std::size_t q,const std::size_t r) {
    std::array<Byte,256> first{};
    for (Byte& b : first) b=static_cast<Byte>(next());
    std::array<Byte,256> second=first;
    const std::uint64_t x=next();
    const std::uint64_t y=next();
    const std::uint64_t a=plain(&first[p],&first[q],&first[r],x,y);
    const std::uint64_t b=shaped(&second[p],&second[q],&second[r],x,y);
    return a==b && std::memcmp(first.data(),second.data(),first.size())==0;
}
int main() {
    std::uint64_t runs=0U;
    for (std::size_t f=0U;f<open_plain.size();++f) {
        for (std::size_t k=0U;k<4096U;++k,++runs) {
            // Offsets 0 to 15 apart: identical, partly overlapping, apart.
            if (!agree(open_plain[f],open_shaped[f],k%16U,(k/16U)%16U,(k/256U)%16U)) {
                std::printf("open function %zu differs\\n",f);
                return 1;
            }
        }
    }
    for (std::size_t f=0U;f<closed_plain.size();++f) {
        for (std::size_t k=0U;k<512U;++k,++runs) {
            if (!agree(closed_plain[f],closed_shaped[f],0U,64U,128U)) {
                std::printf("closed function %zu differs\\n",f);
                return 1;
            }
        }
    }
    std::printf("%llu runs over overlapping and disjoint memory agree\\n",static_cast<unsigned long long>(runs));
    return 0;
}
'''
