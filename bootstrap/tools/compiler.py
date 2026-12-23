"""Create a private compiler with IR and live pre-allocation hooks.

Only input to the driver is the trusted existing CMake/Ninja build. We do
not mutate the LLVM checkout, the stock compiler, or the source to be built.
"""
import argparse
from pathlib import Path
import json
import shutil
import shlex
import subprocess
import sys

ROOT=Path(__file__).resolve().parents[1]


def replace(text,old,new):
    if text.count(old)!=1: raise ValueError('unexpected LLVM source at '+old[:80])
    return text.replace(old,new)


def ir_overlay(text):
    text=replace(text,'#include "clang/CodeGen/BackendUtil.h"',
                 '#include "shaper.hpp"\n#include "clang/CodeGen/BackendUtil.h"')
    return replace(text,'  RunOptimizationPipeline(Action, OS, ThinLinkOS, BC);',
                   '''  stx_boot::Scope PrirodaScope;
  RunOptimizationPipeline(Action, OS, ThinLinkOS, BC);
  if (RequiresCodeGen)
    stx_boot::reshape(*TheModule);''')


def connect(text):
    text=replace(text,'#include "ready_bridge.hpp"','#include "ready_bridge.hpp"\n#include "shaper.hpp"')
    text=replace(text,'    Count previous{};', '    Count previous{};\n    Count signals{};')
    text=replace(text,'    state.count=Totals{};', '    state.count=Totals{};\n    state.signals=0U;')
    text=replace(text,'    describe_exit(dag);','''    describe_exit(dag);
    const MachineInstr& head=*dag.SUnits.front().getInstr();
    const stx_boot::Hints hints=stx_boot::machine(dag.MF.getFunction(),head.getParent());
    if (hints.delay) {
        for (const SUnit& su : dag.SUnits) {
            Service& cost=state.rows[su.NodeNum].service;
            if (cost.lane!=Lane::memory || !(*su.getInstr()).mayLoad()) continue;
            cost.padding+=hints.delay;
            ++state.signals;
        }
    }
    if (hints.output) {
        for (const SDep& edge : dag.ExitSU.Preds) {
            if (!edge.isAssignedRegDep() || !member(dag,edge.getSUnit())) continue;
            Service& cost=state.rows[(*edge.getSUnit()).NodeNum].service;
            cost.demand=std::max(cost.demand,hints.output);
            ++state.signals;
        }
    }''')
    text=replace(text,'        state.count.changed_first+=static_cast<Count>(first!=current.site.index);\n','')
    text=replace(text,'    if (state.log) {\n        state.count.pressure_offers',
                 '    state.count.changed_first+=static_cast<Count>(first!=current.site.index);\n'
                 '    if (state.log) {\n        state.count.pressure_offers')
    text=replace(text,'    if (!active_ || !state.log) return;',
                 '''    if (!active_) return;
    stx_boot::observed(static_cast<unsigned>(owner_.SUnits.size()),state.count.picks,
                       state.count.choices,state.count.changed_first,state.signals,state.cursor.has_value());
    if (!state.log) return;''')
    return text


def build(a):
    for key in ('stock','adapter','engine','libraries','output'):
        setattr(a,key,getattr(a,key).resolve())
    sys.path.insert(0,str(a.adapter/'tools'))
    from build import modify,independent_flags,invoke
    work=a.output
    work.mkdir(parents=True,exist_ok=a.reuse)
    src=ROOT/'llvm'
    private=work/'llvm'
    private.mkdir(exist_ok=a.reuse)
    stock=a.stock
    if work==stock or work.is_relative_to(stock): raise ValueError('need isolated output')
    db=json.loads((stock/'compile_commands.json').read_bytes())
    changes=(
        ('llvm/lib/CodeGen/MachineScheduler.cpp','lib/libLLVMCodeGen.a',modify),
        ('clang/lib/CodeGen/BackendUtil.cpp','lib/libclangCodeGen.a',ir_overlay),
    )
    libs={}
    for path,lib,adapt in changes:
        row,=[item for item in db if item['file'].endswith('/'+path)]
        flags=shlex.split(row['command'])
        if flags.count('-o')!=1 or flags.count(row['file'])!=1: raise ValueError('unrecognized compiler')
        original=Path(row['file'])
        copy=private/original.name
        new=adapt(original.read_text())
        obj=work/Path(row['output']).name
        mapfile=work/(original.stem+'.json')
        marker=work/(original.stem+'.key')
        header=src/'shaper.hpp' if 'BackendUtil' in path else a.adapter/'llvm/ready_bridge.hpp'
        key=json.dumps([row['command'],header.read_text(),new])
        same=(a.reuse and marker.exists() and marker.read_text()==key and obj.exists())
        flags[flags.index('-o')+1]=str(obj)
        if 'MachineScheduler' in path:
            common=independent_flags(flags)
            source=row['file']
        if not same:
            copy.write_text(new)
            mapping={'type':'file','name':str(original),'external-contents':str(copy)}
            mapfile.write_text(json.dumps({'version':0,'use-external-names':False,'roots':[mapping]}))
            invoke([*flags,'-ivfsoverlay',mapfile,'-I',src,'-I',a.adapter/'llvm'],
                   stock,work/(original.stem+'.log'))
            marker.write_text(key)
        archive=work/Path(lib).name
        shutil.copyfile(stock/lib,archive)
        invoke(['llvm-ar','rcs',archive,obj],work,work/('archive-'+original.stem+'.log'))
        if subprocess.check_output(['llvm-ar','t',archive])!=subprocess.check_output(['llvm-ar','t',stock/lib]):
            raise RuntimeError('archive order changed')
        libs[lib]=archive
        print('hook',original.name,flush=True)
    linked=[]
    adapter=private/'bridge.cpp'
    adapter.write_text(connect((a.adapter/'llvm/ready_bridge.cpp').read_text()))
    for file in (adapter,a.adapter/'llvm/gate.cpp',src/'network.cpp',src/'proofs.cpp',src/'windows.cpp',src/'shaper.cpp'):
        flags=list(common)
        obj=work/(file.stem+'.o')
        flags[flags.index(source)]=str(file)
        flags[flags.index('-o')+1]=str(obj)
        invoke([*flags,'-std=c++20','-I',src,'-I',a.adapter/'llvm','-I',a.engine/'include'],
               stock,work/(file.stem+'.log'))
        linked.append(obj)
        print('component',file.name,flush=True)
    words=subprocess.check_output(['ninja','-t','commands','bin/clang-23'],cwd=stock,text=True)
    link=shlex.split(words.strip().splitlines()[-1])
    if link[:2]==[':','&&'] and link[-2:]==['&&',':']: link=link[2:-2]
    if link.count('-o')!=1 or '&&' in link:raise ValueError('unexpected linker command')
    for key,replacement in libs.items():
        if link.count(key)!=1:raise ValueError('archive disappeared')
        link[link.index(key)]=str(replacement)
    link[link.index('-o')+1]=str(work/'clang-23')
    # Include the existing live dispatcher and the same two stock budgets.
    at=min(link.index(str(value)) for value in libs.values())
    link[at:at]=[*linked,a.libraries/'libstx_priroda_dispatch.a',a.libraries/'libstx_priroda.a']
    invoke(link,stock,work/'link.log')
    subprocess.run([work/'clang-23','--version'],check=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('stock','adapter','engine','libraries','output'): p.add_argument(k,type=Path)
    p.add_argument('--reuse',action='store_true')
    build(p.parse_args())
