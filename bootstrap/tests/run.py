"""Build and run every focused check on an isolated worker.

The engine, the gate and the two IR stages are compiled from source with
the installed LLVM. Each program's answers are compared with a reference
that never went through the scheduler. Outputs go to a fresh directory.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

sys.dont_write_bytecode=True
import folds
import memory
import paths

ROOT=Path(__file__).resolve().parents[1]
ADAPTER=ROOT.parent/'scheduler/llvm'


def require(value,reason):
    if not value: raise SystemExit('FAILED '+reason)


def run(args,**options):
    p=subprocess.run(['nice','-n','10',*map(str,args)],capture_output=True,timeout=600,**options)
    if p.returncode:
        raise SystemExit(f'FAILED {" ".join(map(str,args))}\n{p.stderr.decode(errors="replace")[-6000:]}')
    return p.stdout


class Bench:
    def __init__(self,a):
        self.work=a.work.resolve()
        self.work.mkdir(parents=True)
        self.core=a.core.resolve(strict=True)
        self.llvm=[w for path in a.include for w in ('-isystem',path.resolve(strict=True))]
        self.link=a.link
        self.cxx=a.cxx
        self.triple,self.cpu=a.native
        self.flags=['-std=c++20','-O1' if a.sanitize else '-O2','-Wall','-Wextra','-Wshadow','-Wconversion','-pedantic','-Werror',
                    '-fno-rtti','-D_GNU_SOURCE','-D__STDC_CONSTANT_MACROS','-D__STDC_FORMAT_MACROS',
                    '-D__STDC_LIMIT_MACROS','-I',ROOT/'llvm','-I',ADAPTER,'-I',self.core/'include','-I',self.core/'src',
                    *self.llvm]
        self.sanitize=[]
        if a.sanitize:
            self.sanitize=['-fsanitize=address,undefined','-fno-sanitize-recover=all','-fno-omit-frame-pointer']
        self.runtime=['-resource-dir',a.resources.resolve(strict=True)] if a.resources else []
        self.pool=ThreadPoolExecutor(3)

    def compile(self,sources):
        def one(path):
            out=self.work/(path.parent.name+'-'+path.stem+'.o')
            # LLVM's class layouts depend on NDEBUG and the installed library
            # is a release build. The engine and the gate keep their asserts.
            release=['-DNDEBUG'] if '<llvm/' in path.read_text() or 'windows.hpp' in path.read_text() else []
            run([self.cxx,*self.flags,*release,*self.sanitize,'-c',path,'-o',out])
            return out
        return dict(zip(sources,self.pool.map(one,sources)))

    def program(self,name,objects,llvm):
        out=self.work/name
        run([self.cxx,*self.sanitize,*self.runtime,*objects,*(self.link if llvm else []),'-o',out])
        return out

    def shape(self,tool,module,tag,shaping=True,study=''):
        folder=self.work/('records-'+tag)
        folder.mkdir()
        env=dict(os.environ,STX_STUDY=study,STX_SHAPING='reorder' if shaping else 'off',STX_NESTED=str(self.work/'empty.bin'),STX_SHAPE_STATS=str(folder))
        text=run([tool,module],env=env)
        out=self.work/(tag+'.ll')
        out.write_bytes(text)
        if not shaping: return out,None
        record,=folder.glob('unit-*.json')
        return out,json.loads(record.read_bytes())


    def generate(self,tool,triple,cpu,module,tag,mode):
        # One process does the shaping and the code generation. The IR level
        # serves Arm64 only. The machine level serves both targets.
        folder=self.work/('records-'+tag)
        folder.mkdir()
        env=dict(os.environ,STX_SHAPING='off' if mode=='off' else 'on',STX_NESTED=str(self.work/'empty.bin'),
                 STX_SHAPE_STATS=str(folder),STX_READY=mode)
        out=self.work/(tag+'.o')
        p=subprocess.run(['nice','-n','10',str(tool),triple,cpu,str(module),str(out)],env=env,
                         capture_output=True,timeout=600)
        require(p.returncode==0,tag+' '+p.stderr.decode(errors='replace')[-3000:])
        records=[json.loads(f.read_bytes()) for f in folder.glob('unit-*.json')]
        return out,records,p.stderr


def ledger(data,name):
    g=data['gate']
    require(g['improved']+g['equal']+g['rejected']==g['windows'],name+' partition')
    require(g['relieved']<=g['improved'] and g['same_order']<=g['equal'],name+' classes')
    if 'changed' in data: require(data['changed']==g['improved'],name+' changed an order without a win')
    for clock in ('lower','upper'):
        require(g['committed'][clock]<=g['before'][clock]+g['restored_cost'][clock],name+' '+clock+' cost rose')


    if 'memory' in data:
        m=data['memory']
        require(m['cleared_by_type']<=m['cleared'],name+' proofs')


ORDERED=re.compile(r'\b(?:volatile|atomic|fence|call)\b')


def bodies(text):
    out={}
    for m in re.finditer(r'^define [^\n]*@([\w.]+)\([^\n]*\{\n(.*?)^\}',text,re.M|re.S):
        # The advisory mark is the only text the scheduler may add. The
        # printer numbers metadata by first use, so those numbers can shift.
        lines=[re.sub(r', !(?:stx\.ready|pcsections) ![0-9]+','',line) for line in m[2].splitlines()]
        out[m[1]]=[re.sub(r'(!\w+) ![0-9]+',r'\1',line) for line in lines]
    return out


def same_work(before,after):
    # The scheduler may only reorder. Ordered effects may not even do that.
    first=bodies(before.read_text())
    last=bodies(after.read_text())
    require(first.keys()==last.keys() and first,'functions changed')
    moved=0
    for name,lines in first.items():
        require(sorted(lines)==sorted(last[name]),name+' work changed')
        require([x for x in lines if ORDERED.search(x)]==[x for x in last[name] if ORDERED.search(x)],
                name+' ordered effects moved')
        moved+=int(lines!=last[name])
    return moved


def overlap(bench,ir):
    names,text=memory.module(20261222,400)
    source=bench.work/'memory.ll'
    source.write_text(text)
    plain,_=bench.shape(ir,source,'memory-plain',shaping=False)
    first,record=bench.shape(ir,source,'memory-shaped')
    again,other=bench.shape(ir,source,'memory-again')
    require(first.read_bytes()==again.read_bytes() and record==other,'memory two runs differ')
    moved=same_work(plain,first)
    require(moved>len(names)//2,'memory test moved almost nothing')
    for phase in ('macro','stall'): ledger(record[phase],'memory '+phase)
    proofs=record['stall']['memory']
    require(proofs['cleared_by_type'] and proofs['kept_may'] and proofs['kept_must'],'memory proof classes')
    shaped=bench.work/'memory-renamed.ll'
    shaped.write_text(re.sub(r'@(open|closed)(\d+)\(',r'@shaped_\1\2(',first.read_text()).replace('@touch(','@shaped_touch('))
    code=bench.work/'memory-driver.cpp'
    code.write_text(memory.driver(names))
    target=['--target='+bench.triple,'-Wno-override-module','-O1']
    def one(path):
        obj=path.with_suffix('.o')
        run([bench.cxx,*target,*(['-std=c++20'] if path.suffix=='.cpp' else []),'-c',path,'-o',obj])
        return obj
    objects=list(bench.pool.map(one,(plain,shaped,code)))
    program=bench.work/'memory-answers'
    run([bench.cxx,*objects,'-o',program])
    print(run([program]).decode(),end='')
    print('memory',moved,'of',len(names),'functions reordered',
          json.dumps({k:record[k] for k in ('macro','stall')}))
    return names


def placed(path):
    out={}
    for name,lines in bodies(path.read_text()).items():
        block=0
        for line in lines:
            label=re.match(r'([\w.]+):',line)
            if label: block+=1
            made=re.match(r'\s+(%[\w.]+) = ',line)
            if made: out[name,made[1]]=(block,line)
    return out


def answers(bench,tool,tag,names,plain,first):
    # The module as written against the shaped one, and then against the
    # shaped one once more through the machine stage.
    code=bench.work/(tag+'-driver.cpp')
    code.write_text(paths.driver(names))
    def rename(path):
        out=path.with_name(path.stem+'-renamed.ll')
        # Only the private compiler removes the marks on raised work.
        text=re.sub(r', !pcsections ![0-9]+','',path.read_text())
        out.write_text(re.sub(r'@(path\d+|touch)\(',r'@shaped_\1(',text))
        return out
    def one(path):
        obj=path.with_suffix('.o')
        run([bench.cxx,'--target='+bench.triple,'-Wno-override-module','-O1',
             *(['-std=c++20'] if path.suffix=='.cpp' else []),'-c',path,'-o',obj])
        return obj
    base,moved,main_object=bench.pool.map(one,(plain,rename(first),code))
    program=bench.work/(tag+'-answers')
    run([bench.cxx,base,moved,main_object,'-o',program])
    print(run([program]).decode(),end='')
    # The same shaped module again, through the machine stage.
    live,_,_=bench.generate(tool,bench.triple,bench.cpu,rename(first),tag+'-machine','live')
    program=bench.work/(tag+'-machine-answers')
    run([bench.cxx,base,live,main_object,'-o',program])
    print(bench.cpu,run([program]).decode(),end='')


def branches(bench,ir,tool,study):
    # Without a study nothing rises. With it, everything the raising code
    # must drop is checked, since the switch remains.
    raising=study=='raise'
    tag='paths-raise' if raising else 'paths'
    names,text=paths.module(20261223,500)
    source=bench.work/(tag+'.ll')
    source.write_text(text)
    plain,_=bench.shape(ir,source,tag+'-plain',shaping=False)
    first,record=bench.shape(ir,source,tag+'-shaped',study=study)
    again,other=bench.shape(ir,source,tag+'-again',study=study)
    require(first.read_bytes()==again.read_bytes() and record==other,'paths two runs differ')
    b=record['branches']
    ledger(b,'branches')
    if raising: require(b['risen_loads'] and b['risen']>b['risen_loads'] and b['held_loads'],'no work rose, or no load was held')
    else:
        require(b['risen']==0 and b['kept_below'],'work rose above a branch')
        require(b['work_x256']['after']<=b['work_x256']['before'],'an exit runs more')
        toll=record['toll_x256']
        require(toll['after']['instructions']<toll['before']['instructions'],'sinking removed no work')
        s=record['sink']
        require(s['loads'] and s['renamed'] and s['held_needed'] and s['held_memory'],'sinking cases')
    require(all(b['ends'][k] for k in ('call','join','leaves')),'path ends')
    for clock in ('lower','upper'):
        w=b['weighted_x256']
        extra=b['gate']['restored_cost'][clock]
        require(extra or w['committed'][clock]<=w['before'][clock],'an exit paid for another')
    # Nothing is copied, added or lost, in any function.
    # A PHI with one entry is only a name, and sinking may replace it.
    name_only=re.compile(r' = phi \w+ \[[^]]*\]$')
    def shape_of(path):
        out={}
        for n,lines in bodies(path.read_text()).items():
            lines=[x for x in lines if not name_only.search(x)]
            labels=sum(bool(re.match(r'\w+:',x)) for x in lines)
            out[n]=(len(lines),labels,[x for x in lines if ORDERED.search(x)])
        return out
    require(shape_of(plain)==shape_of(first),'a block or an operation was copied')
    # An operation in a new block may not keep a promise that is undefined
    # to break. !range only yields poison and may stay.
    before,after=placed(plain),placed(first)
    # Every block here is written after the one that leads to it. Work can
    # sink and rise again, so the counts agree only within what sank.
    # Addresses fold into their readers and follow them. Those moves are not
    # counted as work, so only the others are compared with the counters.
    stayed=[k for k in before if k in after and ' = getelementptr ' not in before[k][1]]
    require(all(name_only.search(before[k][1]) for k in before if k not in after),'an operation vanished')
    rose=[k for k in stayed if after[k][0]<before[k][0]]
    sank=[k for k in stayed if after[k][0]>before[k][0]]
    gone=record['sunk']+b['sunk']
    require(sank and abs(len(rose)-b['risen'])<=gone and len(sank)<=gone,'raised or sunk count')
    require(raising or not rose,'work rose above a branch')
    require(not raising or any('!noundef' in before[k][1] for k in rose),'no promise was at stake')
    require(not any('!noundef' in after[k][1] for k in rose),'a promise rose above its branch')
    answers(bench,tool,tag,names,plain,first)
    print('branches',study or 'default',json.dumps(dict(b,sink=record['sink'],toll=record['toll_x256'])))


def folding(bench,ir,tool):
    names,text=folds.module(20261224,500)
    source=bench.work/'folds.ll'
    source.write_text(text)
    plain,_=bench.shape(ir,source,'folds-plain',shaping=False)
    first,record=bench.shape(ir,source,'folds-shaped')
    again,other=bench.shape(ir,source,'folds-again')
    require(first.read_bytes()==again.read_bytes() and record==other,'folds two runs differ')
    require(record['folded']>len(names) and record['stall']['gate']['improved']>len(names)//4,'nothing folded or moved')
    for phase in ('macro','stall'): ledger(record[phase],'folds '+phase)
    # Folded operations move with their readers, but none is copied or lost.
    def work(path):
        return {n:sorted(re.sub(r'%[\w.]+','%',x) for x in lines) for n,lines in bodies(path.read_text()).items()}
    require(work(plain)==work(first),'a folded operation was copied or lost')
    answers(bench,tool,'folds',names,plain,first)
    print('folds',json.dumps(dict(folded=record['folded'],toll=record['toll_x256'],stall=record['stall']['gate'])))


FREQUENCY='''target triple = "aarch64-unknown-linux-gnu"
define i64 @child(i64 %x) nounwind noinline {
  %a = mul i64 %x, 7
  %b = add i64 %a, 3
  ret i64 %b
}
define i64 @parent(i64 %n) nounwind {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %j, %next ]
  %s = phi i64 [ 0, %entry ], [ %t, %next ]
  %rare = icmp eq i64 %i, 5
  br i1 %rare, label %call, label %next, !prof !0
call:
  %c = call i64 @child(i64 %i)
  br label %next
next:
  %t = phi i64 [ %s, %loop ], [ %c, %call ]
  %j = add i64 %i, 1
  %more = icmp ult i64 %j, %n
  br i1 %more, label %loop, label %done, !prof !1
done:
  ret i64 %t
}
!0 = !{!"branch_weights", i32 TAKEN, i32 1000}
!1 = !{!"branch_weights", i32 1000, i32 1}
'''


def frequency(bench,ir):
    # The same static call, reached a thousand times more or less often.
    seen=[]
    for taken in (1,1000,1000000):
        source=bench.work/f'frequency-{taken}.ll'
        source.write_text(FREQUENCY.replace('TAKEN',str(taken)))
        out,record=bench.shape(ir,source,f'frequency-{taken}-shaped')
        seen.append((record['nested_static'],record['nested_expected'],record['stall']['weighted_x256']))
        # Weights are advice. Only the advisory mark may follow them here.
        text=bodies(out.read_text())
        require(taken==1 or text==first,'a likelihood moved work')
        first=text
    static={s for s,_,_ in seen}
    require(len(static)==1,'static cost follows a likelihood')
    cold,warm,hot=[e for _,e,_ in seen]
    require(cold<warm<hot and cold<=2*static.pop()<hot,'expected cost ignores the visits')
    print('frequency',[(s,e) for s,e,_ in seen])


BOUNDS='''target triple = "aarch64-unknown-linux-gnu"
define i64 @straight(i64 %x) nounwind noinline {
  %a = mul i64 %x, 7
  %b = mul i64 %a, %x
  ret i64 %b
}
define i64 @loop(i64 %n) nounwind noinline {
entry:
  br label %again
again:
  %i = phi i64 [ 0, %entry ], [ %j, %again ]
  %j = add i64 %i, 3
  %more = icmp ult i64 %j, %n
  br i1 %more, label %again, label %done
done:
  ret i64 %j
}
define i64 @one(i64 %x) nounwind noinline {
  %a = call i64 @straight(i64 %x)
  ret i64 %a
}
define i64 @two(i64 %x) nounwind noinline {
  %a = call i64 @loop(i64 %x)
  ret i64 %a
}
define i64 @leaves(i64 %x, i1 %t) nounwind noinline {
entry:
  %a = add i64 %x, 1
  br i1 %t, label %then, label %other
then:
  %b = mul i64 %a, %a
  %c = mul i64 %b, %a
  ret i64 %c
other:
  ret i64 %a
}
'''


def bounds(bench,ir):
    source=bench.work/'bounds.ll'
    source.write_text(BOUNDS)
    out,record=bench.shape(ir,source,'bounds-shaped')
    text=out.read_text()
    nodes=dict(re.findall(r'^(!\d+) = !\{(.*)\}$',text,re.M))
    def marks(name):
        body=re.search(r'@'+name+r'\(.*?^\}',text,re.M|re.S)[0]
        found=[nodes[m].split(', ') for m in re.findall(r'!stx\.ready (!\d+)',body)]
        return [[None if x=='null' else int(x.split()[-1]) for x in row] for row in found]
    (_,_,least,most),=marks('one')
    require(0<least<=most and most>=6,'a straight callee has both bounds')
    (_,_,least,most),=marks('two')
    require(least>=1 and most is None,'a loop has no known longest cost')
    first=marks('leaves')[0]
    # Two dependent products and the return, on one of the two paths.
    require(first[:2]==[0,7],'demand on a value used behind a branch')
    require(record['bounded_functions']==3,'bounded functions')
    print('bounds: straight, looping and conditional demands checked')


def regions(log,name):
    # Each READY line comes after the bridge has checked every dependence
    # of the final listing, whatever chose it.
    totals=dict(regions=0,improved=0,equal=0,rejected=0,incoming=0,planned=0,final=0,strayed=0)
    for row in log.splitlines():
        if not row.startswith(b'READY '): continue
        parts=[int(x) for x in row[6:].split()]
        order=parts[26:]
        require(len(order)==parts[0],name+' listing')
        totals['regions']+=1
        totals['strayed']+=int(parts[10]!=0)
        if parts[1]: continue
        verdict=('improved','equal','rejected')[parts[11]]
        totals[verdict]+=1
        totals['incoming']+=parts[12]
        totals['planned']+=parts[14]
        totals['final']+=parts[16]
    return totals


def machine(bench,tool,names):
    plain=bench.work/'memory-plain.ll'
    renamed=bench.work/'memory-source-renamed.ll'
    renamed.write_text(re.sub(r'@(open|closed)(\d+)\(',r'@shaped_\1\2(',plain.read_text()).replace('@touch(','@shaped_touch('))
    jobs=[(triple,cpu,mode) for triple,cpu in (('aarch64-unknown-linux-gnu','apple-m1'),
          ('aarch64-unknown-linux-gnu','cortex-a53'),(bench.triple,bench.cpu)) for mode in ('live','again','audit')]
    def one(job):
        triple,cpu,mode=job
        tag='-'.join(('machine',triple.split('-')[0]+triple.split('-')[1],cpu,mode))
        return job,bench.generate(tool,triple,cpu,renamed,tag,'live' if mode=='again' else mode)
    done=dict(bench.pool.map(one,jobs))
    for triple,cpu in dict.fromkeys(job[:2] for job in jobs):
        live,again,audit=[done[triple,cpu,mode] for mode in ('live','again','audit')]
        require(live[0].read_bytes()==again[0].read_bytes() and live[1]==again[1],cpu+' two runs differ')
        require(live[0].read_bytes()==audit[0].read_bytes(),cpu+' logging changed code')
        print(cpu,'audit',json.dumps(regions(audit[2],cpu)))
        for record in live[1]:
            ledger(record['machine'],cpu)
            m=record['machine']
            require(m['strayed_broke_rule']==0,cpu+' a strayed region broke the rule')
            print(cpu,json.dumps(dict(m,macro=record['macro']['gate'],stall=record['stall']['gate'])))
    # The machine stage alone, executed on this host against stock LLVM.
    base,_,_=bench.generate(tool,bench.triple,bench.cpu,plain,'machine-stock','off')
    program=bench.work/'machine-answers'
    run([bench.cxx,base,done[bench.triple,bench.cpu,'live'][0],bench.work/'memory-driver.o','-o',program])
    print(bench.cpu,run([program]).decode(),end='')


def main(a):
    bench=Bench(a)
    core=[bench.core/'src'/f for f in ('encoder.cpp','ready.cpp','residency.cpp','bound.cpp','window.cpp','blocks.cpp','reserve.cpp','order.cpp')]
    bridge=ADAPTER/'ready_bridge.cpp'
    boot=[ROOT/'llvm'/f for f in ('network.cpp','bounds.cpp','proofs.cpp','folds.cpp','lives.cpp','binder.cpp','windows.cpp','sinking.cpp','branches.cpp','shaper.cpp')]
    tests=ROOT/'tests'
    made=bench.compile([*core,ADAPTER/'gate.cpp',ADAPTER/'study.cpp',bridge,*boot,*[tests/f for f in ('network.cpp','gate.cpp','ir.cpp','machine.cpp')]])
    engine=[made[f] for f in core]+[made[ADAPTER/'gate.cpp'],made[ADAPTER/'study.cpp']]
    network=bench.program('network',[made[tests/'network.cpp'],made[boot[0]],made[boot[1]]],False)
    gate=bench.program('gate',[made[tests/'gate.cpp'],*engine],False)
    ir=bench.program('ir',[made[tests/'ir.cpp'],*engine,*[made[f] for f in boot]],True)
    program=bench.program('machine',[made[tests/'machine.cpp'],made[bridge],*engine,*[made[f] for f in boot]],True)
    print(run([network]).decode(),end='')
    # Once as built, and once with evictions priced, which only a study asks.
    print(run([gate]).decode(),end='')
    print(run([gate],env=dict(os.environ,STX_STUDY='evictions')).decode(),end='')
    (bench.work/'empty.bin').write_bytes(struct.pack('<QQQ',0x535458424f4f5401,1,80)+bytes(56))
    for module,reference in (('kernel.ll','check.cpp'),):
        name=Path(module).stem
        first,record=bench.shape(ir,tests/module,name)
        again,other=bench.shape(ir,tests/module,name+'-again')
        require(first.read_bytes()==again.read_bytes() and record==other,name+' two runs differ')
        for phase in ('macro','stall'): ledger(record[phase],name+' '+phase)
        obj=bench.work/(name+'-shaped.o')
        run([bench.cxx,'--target='+bench.triple,'-O2','-Wno-override-module','-c',first,'-o',obj])
        answers=bench.work/(name+'-answers')
        run([bench.cxx,'-std=c++20','-O2',tests/reference,obj,'-o',answers])
        print(run([answers]).decode(),end='')
        print(name,json.dumps({k:record[k] for k in ('sink','macro','stall')}))
    frequency(bench,ir)
    bounds(bench,ir)
    names=overlap(bench,ir)
    machine(bench,program,names)
    folding(bench,ir,program)
    for study in ('','raise'): branches(bench,ir,program,study)
    print('all checks passed')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('core',type=Path,help='stx_priroda checkout')
    p.add_argument('work',type=Path,help='output directory that does not exist yet')
    p.add_argument('--include',type=Path,action='append',required=True,help='LLVM headers, repeatable')
    p.add_argument('--link',action='append',required=True,help='LLVM library to link, repeatable')
    p.add_argument('--native',nargs=2,metavar=('TRIPLE','CPU'),default=('x86_64-unknown-linux-gnu','x86-64'),
                   help='what this host runs, for the programs that are executed')
    p.add_argument('--cxx',default='clang++')
    p.add_argument('--sanitize',action='store_true')
    p.add_argument('--resources',type=Path,help='Clang resource directory with the sanitizer runtimes')
    main(p.parse_args())
