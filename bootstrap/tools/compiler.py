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
    stx_boot::reshape(*TheModule, *TM);''')


def keep_raised(text):
    # Only instructions a study raised are left alone. Without that study
    # none are marked and the pass runs as LLVM wrote it.
    text=replace(text,'using namespace llvm;','#include "ready_bridge.hpp"\nusing namespace llvm;')
    debug=('    if (MI.isDebugOrPseudoInstr() || MI.isFakeUse()) {\n'
           '      if (MI.isDebugValue())\n        ProcessDbgInst(MI);')
    text=replace(text,debug,'    if (stx_llvm::raised(MI))\n      continue;\n\n'+debug)
    end='  releaseMemory();\n  return EverMadeChange;\n}'
    return replace(text,end,'  stx_llvm::release(MF);\n'+end)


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
        ('llvm/lib/CodeGen/MachineSink.cpp','lib/libLLVMCodeGen.a',keep_raised),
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
        if lib not in libs: shutil.copyfile(stock/lib,archive)
        invoke(['llvm-ar','rcs',archive,obj],work,work/('archive-'+original.stem+'.log'))
        if subprocess.check_output(['llvm-ar','t',archive])!=subprocess.check_output(['llvm-ar','t',stock/lib]):
            raise RuntimeError('archive order changed')
        libs[lib]=archive
        print('hook',original.name,flush=True)
    linked=[]
    for file in (a.adapter/'llvm/ready_bridge.cpp',a.adapter/'llvm/gate.cpp',a.adapter/'llvm/study.cpp',src/'network.cpp',src/'bounds.cpp',src/'proofs.cpp',src/'folds.cpp',src/'lives.cpp',src/'binder.cpp',src/'windows.cpp',src/'sinking.cpp',src/'branches.cpp',src/'shaper.cpp'):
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
    link[at:at]=[*linked,a.libraries/'libstx_priroda_stalls.a',a.libraries/'libstx_priroda_dispatch.a',a.libraries/'libstx_priroda.a']
    invoke(link,stock,work/'link.log')
    subprocess.run([work/'clang-23','--version'],check=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('stock','adapter','engine','libraries','output'): p.add_argument(k,type=Path)
    p.add_argument('--reuse',action='store_true')
    build(p.parse_args())
