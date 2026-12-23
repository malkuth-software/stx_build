"""Functions full of operations that fold into the instruction reading them.

Addresses are made in several steps from computed indices, one step is read
by several accesses, some by none in their own block, and some reach a PHI.
Narrowing and widening casts join the chains. The accesses overlap, so a
dependence lost on the way through a folded operation changes the answer.
"""
import random

HEAD='target triple = "aarch64-unknown-linux-gnu"\n'


class Maker:
    def __init__(self,rng):
        self.rng=rng
        self.lines=[]
        self.count=0
        self.label='entry'

    def fresh(self):
        self.count+=1
        return f'%v{self.count}'

    def emit(self,text): self.lines.append('  '+text)

    def start(self,label):
        self.lines.append(label+':')
        self.label=label

    def let(self,text):
        out=self.fresh()
        self.emit(f'{out} = {text}')
        return out

    def step(self,words,places):
        # A place is an address and the words that are left behind it.
        rng=self.rng
        kind=rng.random()
        pick=lambda: rng.choice(words[-10:])
        if kind<.2:
            index=self.let(f'and i64 {pick()}, 7')
            if rng.random()<.5:
                narrow=self.let(f'trunc i64 {index} to i32')
                index=self.let(f'zext i32 {narrow} to i64')
            places.append((self.let(f'getelementptr i64, ptr {rng.choice(("%p","%q"))}, i64 {index}'),8))
        elif kind<.42:
            base,room=rng.choice(places[-8:])
            by=rng.randrange(0,min(room,4)+1)
            places.append((self.let(f'getelementptr i8, ptr {base}, i64 {8*by}'),room-by))
        elif kind<.62: words.append(self.let(f'load i64, ptr {rng.choice(places[-8:])[0]}, align 8'))
        elif kind<.74: self.emit(f'store i64 {pick()}, ptr {rng.choice(places[-8:])[0]}, align 8')
        elif kind<.8:
            narrow=self.let(f'trunc i64 {pick()} to i32')
            words.append(self.let(f'zext i32 {narrow} to i64'))
        elif kind<.83: self.emit(f'call void @touch(ptr {rng.choice(places[-8:])[0]})')
        else: words.append(self.let(f'{rng.choice(("add","mul","xor","sub"))} i64 {pick()}, {pick()}'))

    def fork(self,words,places,depth):
        rng=self.rng
        self.count+=1
        then,other,join=[f'{n}{self.count}' for n in ('then','else','join')]
        test=self.let(f'icmp ult i64 {rng.choice(words)}, {rng.choice(words)}')
        self.emit(f'br i1 {test}, label %{then}, label %{other}')
        ends=[]
        for name in (then,other):
            self.start(name)
            inner,seen=list(words),list(places)
            self.body(inner,seen,depth)
            ends.append((inner[-1],seen[-1],self.label))
            self.emit(f'br label %{join}')
        self.start(join)
        words.append(self.let('phi i64 '+', '.join(f'[ {w}, %{l} ]' for w,_,l in ends)))
        places.append((self.let('phi ptr '+', '.join(f'[ {p[0]}, %{l} ]' for _,p,l in ends)),min(p[1] for _,p,_ in ends)))

    def body(self,words,places,depth):
        for _ in range(self.rng.randrange(4,22)): self.step(words,places)
        if depth:
            self.fork(words,places,depth-1)
            for _ in range(self.rng.randrange(2,12)): self.step(words,places)


def module(seed,count):
    rng=random.Random(seed)
    parts=[HEAD,'''define void @touch(ptr %p) nounwind noinline {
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
        words=['%x','%y','%d']
        maker.body(words,[('%p',8),('%q',8)],rng.randrange(0,3))
        maker.emit(f'ret i64 {words[-1]}')
        names.append(f'path{k}')
        # The signature is that of the branching functions, for one driver.
        parts.append(f'define i64 @path{k}(ptr align 8 %p, ptr align 8 %q, ptr align 8 %g, i64 %x, i64 %y, i64 %d) '
                     'nounwind {\n'+'\n'.join(maker.lines)+'\n}\n')
    return names,''.join(parts)
