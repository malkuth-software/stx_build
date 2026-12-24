"""Create a private compiler with IR and live pre-allocation hooks.

Only input to the driver is the trusted existing CMake/Ninja build: stock,
or the patched base that base.py builds from the source fixes in
bootstrap/patches. The hooked files are read from the source that build
names, so on the base they carry the fixes too. We do not mutate the LLVM
checkout, the input build, or the source to be built.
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


def own_registers(text):
    # With STX_REGISTERS=own or loops on Arm64 Priroda assigns registers and greedy
    # allocates only the functions it left alone (docs/registers.md).
    # Without the switch the pipeline is LLVM's own.
    text=replace(text,'using namespace llvm;','#include "registers.hpp"\nusing namespace llvm;')
    text=replace(text,'  // Add the selected register allocation pass.\n  addPass(createRegAllocPass(true));\n',
                 '''  // Add the selected register allocation pass.
  if (stx_llvm::assigns_registers(*TM)) {
    addPass(stx_llvm::create_assignment());
    addPass(createGreedyRegisterAllocator(stx_llvm::left_to_greedy));
  } else
    addPass(createRegAllocPass(true));
  if (stx_llvm::reports_registers(*TM))
    addPass(stx_llvm::create_register_report());
''')
    return text


def checked_order(order):
    """An ld64 order file whose digest matches FILE.sha256 beside it."""
    import hashlib
    order=order.resolve(strict=True)
    want=Path(str(order)+'.sha256').read_text().split()[0]
    with order.open('rb') as f:
        if hashlib.file_digest(f,'sha256').hexdigest()!=want: raise ValueError('order file does not match its digest')
    return order


def sanitizer(a):
    # Only the private components are instrumented; LLVM's own code is not.
    if not a.sanitize: return []
    return ['-fsanitize=address,undefined','-fno-sanitize-recover=all','-fno-omit-frame-pointer']


def runtime(a):
    if not a.sanitize: return []
    if not a.sanitizer_resources: raise ValueError('--sanitize needs --sanitizer-resources')
    return ['-resource-dir',str(a.sanitizer_resources.resolve(strict=True))]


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
        ('llvm/lib/CodeGen/TargetPassConfig.cpp','lib/libLLVMCodeGen.a',own_registers),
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
        header=src/'shaper.hpp' if 'BackendUtil' in path else a.adapter/'llvm/registers.hpp' if 'TargetPassConfig' in path else a.adapter/'llvm/ready_bridge.hpp'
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
    for file in (a.adapter/'llvm/ready_bridge.cpp',a.adapter/'llvm/gate.cpp',a.adapter/'llvm/study.cpp',a.adapter/'llvm/registers.cpp',src/'network.cpp',src/'bounds.cpp',src/'proofs.cpp',src/'folds.cpp',src/'lives.cpp',src/'binder.cpp',src/'windows.cpp',src/'sinking.cpp',src/'branches.cpp',src/'requests.cpp',src/'shaper.cpp'):
        flags=list(common)
        obj=work/(file.stem+'.o')
        flags[flags.index(source)]=str(file)
        flags[flags.index('-o')+1]=str(obj)
        invoke([*flags,'-std=c++20','-I',src,'-I',a.adapter/'llvm','-I',a.engine/'include',*sanitizer(a)],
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
    # An input build configured with an order file (base.py --order-file) already passes it here.
    if a.order_file is not None and not any(w.startswith('-Wl,-order_file,') for w in link):
        link.insert(link.index('-o'),'-Wl,-order_file,'+str(checked_order(a.order_file)))
    invoke([*link,*sanitizer(a),*runtime(a)],stock,work/'link.log')
    subprocess.run([work/'clang-23','--version'],check=True)
    if a.llc: build_llc(a,db,libs,common,source)


def build_llc(a,db,libs,common,source):
    # An llc with the same hooks, for MIR tests of single passes. The stock
    # tree never built LLVM's MIR parser, so it is compiled here with the
    # tree's own commands into a private archive.
    from build import invoke
    stock=a.stock
    work=a.output/'llc'
    work.mkdir(exist_ok=True)
    def compile_row(row):
        flags=shlex.split(row['command'])
        if flags.count('-o')!=1: raise ValueError('unrecognized compiler')
        obj=work/Path(row['output']).name
        flags[flags.index('-o')+1]=str(obj)
        invoke(flags,stock,work/(obj.name+'.log'))
        return obj
    parser=[compile_row(row) for row in db if '/LLVMMIRParser.dir/' in row['output']]
    if not parser: raise ValueError('no MIR parser in the compile database')
    mir=work/'libLLVMMIRParser.a'
    mir.unlink(missing_ok=True)
    invoke(['llvm-ar','rcs',mir,*parser],work,work/'archive-mir.log')
    tools={}
    for row in db:
        if '/tools/llc/' in row['file']: tools[str(Path(row['output']).relative_to(stock))]=compile_row(row)
    flags=list(common)
    detached=work/'detached.o'
    flags[flags.index(source)]=str(a.adapter/'llvm/detached.cpp')
    flags[flags.index('-o')+1]=str(detached)
    invoke([*flags,'-std=c++20','-I',a.adapter/'llvm','-I',a.engine/'include',*sanitizer(a)],stock,work/'detached.log')
    words=subprocess.check_output(['ninja','-t','commands','bin/llc'],cwd=stock,text=True)
    link=shlex.split(words.strip().splitlines()[-1])
    if link[:2]==[':','&&'] and link[-2:]==['&&',':']: link=link[2:-2]
    if link.count('-o')!=1 or '&&' in link: raise ValueError('unexpected linker command')
    for key,replacement in tools.items():
        if link.count(key)!=1: raise ValueError('llc object disappeared')
        link[link.index(key)]=str(replacement)
    if link.count('lib/libLLVMMIRParser.a')!=1: raise ValueError('MIR parser not linked')
    link[link.index('lib/libLLVMMIRParser.a')]=str(mir)
    replaced=[]
    for key,replacement in libs.items():
        if key in link:
            link[link.index(key)]=str(replacement)
            replaced.append(str(replacement))
    link[link.index('-o')+1]=str(work/'llc')
    at=min(link.index(value) for value in replaced)
    parts=[a.output/'ready_bridge.o',a.output/'gate.o',a.output/'study.o',a.output/'registers.o',detached]
    link[at:at]=[*parts,a.libraries/'libstx_priroda_stalls.a',a.libraries/'libstx_priroda_dispatch.a',a.libraries/'libstx_priroda.a']
    invoke([*link,*sanitizer(a),*runtime(a)],stock,work/'link.log')
    subprocess.run([work/'llc','--version'],check=True,stdout=subprocess.DEVNULL)
    print('llc',work/'llc',flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('stock',type=Path,help='the input build: stock, or a patched base from base.py')
    for k in ('adapter','engine','libraries','output'): p.add_argument(k,type=Path)
    p.add_argument('--reuse',action='store_true')
    p.add_argument('--llc',action='store_true',help='also link an llc with the same hooks')
    p.add_argument('--sanitize',action='store_true',help='address and undefined-behaviour sanitizers in the private components')
    p.add_argument('--sanitizer-resources',type=Path,help='a Clang 23 resource directory with the sanitizer runtimes')
    p.add_argument('--order-file',type=Path,help='an ld64 order file for the private clang-23 when the input build has none')
    build(p.parse_args())
