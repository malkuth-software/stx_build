#!/usr/bin/env python3
"""Observe pre-allocation decisions in a private LLVM 23.1.7 release build.

Read a trusted Ninja/Clang build only. The experiment recompiles one C++
file through an overlay and relinks in a new directory. Never edit the
input tree or substitute the instrumented compiler for the user's compiler.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess


def run(command,cwd):
    p=subprocess.run(command,capture_output=True,text=True,timeout=300,cwd=cwd)
    if p.returncode: raise RuntimeError(p.stderr[-1600:])
    return p


def observe(source):
    def part(begin,end,edits):
        nonlocal source
        start=source.index(begin)
        stop=source.index(end,start)
        block=source[start:stop]
        for old,new in edits:
            if block.count(old)!=1: raise ValueError('check source version at '+old[:60])
            block=block.replace(old,new)
        source=source[:start]+block+source[stop:]
    key='    // Fall through to original instruction order.'
    part('bool GenericScheduler::tryCandidate(', 'void GenericScheduler::pickNodeFromQueue(',[
         (key,'''    llvm::errs() << "PRIRODA fallback " << (*Zone).isTop() << ' '
                 << (*Cand.SU).NodeNum << ' ' << (*TryCand.SU).NodeNum << '\\n';
'''+key)])
    key='    if (tryCandidate(Cand, TryCand, ZoneArg)) {'
    part('void GenericScheduler::pickNodeFromQueue(', 'SUnit *GenericScheduler::pickNodeBidirectional(',[
         (key,'''    const bool TakesSlot = tryCandidate(Cand, TryCand, ZoneArg);
    llvm::errs() << "PRIRODA candidate " << Zone.isTop() << ' ' << (*SU).NodeNum
                 << ' ' << TakesSlot << ' ' << static_cast<unsigned>(TryCand.Reason)
                 << ' ' << static_cast<unsigned>(Cand.Reason) << '\\n';
    if (TakesSlot) {''')])
    key='  tracePick(Cand);'
    part('SUnit *GenericScheduler::pickNodeBidirectional(', 'SUnit *GenericScheduler::pickNode(',[
         (key,'''  llvm::errs() << "PRIRODA compare " << (*BotCand.SU).NodeNum << ' '
               << (*TopCand.SU).NodeNum << ' ' << static_cast<unsigned>(Cand.Reason) << '\\n';
'''+key)])
    key='  NumInstrsScheduledPreRA += 1;'
    part('SUnit *GenericScheduler::pickNode(', '  return SU;\n}',[
         (key,'''  llvm::errs() << "PRIRODA pick " << IsTopNode << ' ' << (*SU).NodeNum
               << ' ' << RegionPolicy.DisableLatencyHeuristic << ' '
               << RegionPolicy.OnlyTopDown << ' ' << RegionPolicy.OnlyBottomUp << '\\n';
'''+key)])
    return source


def relink(build,out):
    db=json.loads((build/'compile_commands.json').read_bytes())
    row,=[r for r in db if r['file'].endswith('/llvm/lib/CodeGen/MachineScheduler.cpp')
          and r['output'].endswith('/LLVMCodeGen.dir/MachineScheduler.cpp.o')]
    path=Path(row['file'])
    modified=out/path.name
    modified.write_text(observe(path.read_text()))
    table=(path.parents[2]/'include/llvm/CodeGen/MachineScheduler.h').read_text()
    enums=table.split('enum CandReason : uint8_t {',1)[1].split('};',1)[0]
    names=[x.strip() for x in enums.split(',') if x.strip()]
    if not all(re.fullmatch('[A-Za-z0-9_]+',n) for n in names): raise ValueError('candidate taxonomy changed')
    overlay=out/'vfs.json'
    mapping={'type':'file','name':str(path),'external-contents':str(modified)}
    overlay.write_text(json.dumps({'version':0,'use-external-names':False,'roots':[mapping]}))
    obj=out/'MachineScheduler.cpp.o'
    line=shlex.split(row['command'])
    if line.count('-o')!=1 or '-ivfsoverlay' in line: raise ValueError('expected ordinary release build')
    line[line.index('-o')+1]=str(obj)
    run([*line,'-ivfsoverlay',overlay],build)
    lib='lib/libLLVMCodeGen.a'
    archive=out/Path(lib).name
    shutil.copyfile(build/lib,archive)
    run(['llvm-ar','rcs',archive,obj],out)
    if run(['llvm-ar','t',archive],out).stdout!=run(['llvm-ar','t',build/lib],out).stdout:
        raise ValueError('archive membership changed')
    link=run(['ninja','-t','commands','bin/clang-23'],build).stdout.splitlines()[-1]
    args=shlex.split(link)
    if args[:2]==[':','&&'] and args[-2:]==['&&',':']: args=args[2:-2]
    if args.count(lib)!=1 or args.count('-o')!=1 or '&&' in args: raise ValueError('inspect linker line')
    binary=out/'clang-23'
    args[args.index(lib)]=str(archive)
    args[args.index('-o')+1]=str(binary)
    run(args,build)
    return binary,names


def parse(log,names):
    picks=[]
    step=[]
    for line in log.splitlines():
        if not line.startswith('PRIRODA '): continue
        _,event,*values=line.split()
        x=list(map(int,values))
        if event=='pick':
            top,node,disable,first,last=x
            picks.append(dict(from_top=bool(top),node=node,latency_suppressed=bool(disable),
                              top_down=bool(first),bottom_up=bool(last),comparisons=step))
            step=[]
        elif event=='compare':
            step.append(dict(event=event,bottom=x[0],top=x[1],reason=names[x[2]]))
        elif event=='candidate':
            step.append(dict(event=event,top=bool(x[0]),node=x[1],wins=bool(x[2]),
                             incoming=names[x[3]],incumbent=names[x[4]]))
        elif event=='fallback':
            step.append(dict(event=event,top=bool(x[0]),incumbent=x[1],incoming=x[2]))
        else: raise ValueError(event)
    if not picks or step: raise ValueError('incomplete trace')
    return picks


def main(a):
    build=a.build.resolve()
    out=a.out.resolve()
    out.mkdir(exist_ok=False)
    trial,names=relink(build,out)
    inputs=Path(__file__).resolve().parent/'input'
    for f in ('scene.cpp','scene.hpp'): shutil.copyfile(inputs/f,out/f)
    data={}
    for cpu in ('apple-m1','cortex-a55'):
        for label,extras in [('default',[]),('latency',['-Xclang','-target-feature','-Xclang','-disable-latency-sched-heuristic']),
                             ('topdown',['-mllvm','-misched-prera-direction=topdown'])]:
            key=cpu+'-'+label
            flags=['-O3','-std=c++20','-c','scene.cpp','-mcpu='+cpu,
                   '-resource-dir',build/'lib/clang/23','-isysroot',a.sdk,
                   '-nostdinc++','-isystem',a.libcxx,'-o','study.o',*extras]
            run([build/'bin/clang-23',*flags],out)
            original=(out/'study.o').read_bytes()
            printed=run([trial,*flags,'-mllvm','-filter-print-funcs=shuffleboard_score',
                        '-mllvm','-print-before=machine-scheduler','-mllvm','-print-after=machine-scheduler'],out)
            if (out/'study.o').read_bytes()!=original: raise ValueError('observation changed object')
            dis=run(['llvm-objdump','-d','--no-show-raw-insn',out/'study.o'],out).stdout
            code=[' '.join(line.split()[1:]) for line in dis.splitlines() if re.match(r'^\s*[0-9a-f]+:',line)]
            picks=parse(printed.stderr,names)
            data[key]=dict(identical=True,assembly=code,selections=picks)
            print(key,len(picks),[p['node'] for p in picks],Counter(p['latency_suppressed'] for p in picks),
                  Counter(c['event'] for p in picks for c in p['comparisons']))
    (out/'choices.json').write_text(json.dumps(data,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('build',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--sdk',required=True)
    p.add_argument('--libcxx',required=True)
    main(p.parse_args())
