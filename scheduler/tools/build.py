#!/usr/bin/env python3
"""Build a private instrumented Clang from a trusted, static LLVM 23 Ninja tree.

Only substitute the scheduling implementation inside a copy of its archive.
Compile the live ready-queue adapter separately in C++20. The original build
and sources are read-only inputs. Run on a designated worker.
"""
import argparse
import json
from pathlib import Path
import shlex
import shutil
import subprocess

ROOT=Path(__file__).resolve().parents[1]


def once(text,needle,new):
    if text.count(needle)!=1: raise ValueError('check this LLVM revision at '+needle[:80])
    return text.replace(needle,new)


def modify(text):
    text=once(text,'using namespace llvm;','#include "ready_bridge.hpp"\nusing namespace llvm;')
    begin=text.index('void ScheduleDAGMILive::schedule() {')
    end=text.index('\n}',begin)
    block=text[begin:end]
    block=once(block,'  postProcessDAG();','  postProcessDAG();\n  stx_llvm::Region Priroda(*this);')
    block=once(block,'  placeDebugValues();','  Priroda.finish();\n  placeDebugValues();')
    text=text[:begin]+block+text[end:]
    # Disable only the optional pressure tables the displaced comparator
    # would consume. Target-requested lane tracking stays intact.
    begin=text.index('void GenericScheduler::initPolicy(')
    end=text.index('\n}',begin)
    block=once(text[begin:end],'  if (!EnableRegPressure) {',
               '  if (!EnableRegPressure || (!RegionPolicy.ShouldTrackLaneMasks &&\n'
               '                             stx_llvm::suppliesPressure(MF))) {')
    text=text[:begin]+block+text[end:]
    begin=text.index('SUnit *GenericScheduler::pickNode(bool &IsTopNode) {')
    end=text.index('\n}',begin)
    change='''  if (stx_llvm::owns(*DAG)) {
    // Refresh pending nodes and remove hazards. Priroda follows its
    // route through whatever this queue has released.
    (void)Top.pickOnlyChoice();
    SU = stx_llvm::pick(*DAG, Top);
    IsTopNode = true;
  } else if (RegionPolicy.OnlyTopDown) {'''
    block=once(text[begin:end],'  if (RegionPolicy.OnlyTopDown) {',change)
    text=text[:begin]+block+text[end:]
    begin=text.index('bool GenericScheduler::tryCandidate(')
    at=text.index('{',begin)+1
    return text[:at]+'\n  stx_llvm::generic(*DAG);'+text[at:]


def invoke(args,folder,log):
    with log.open('w') as f:
        p=subprocess.run(args,cwd=folder,stdout=f,stderr=f,timeout=450)
    if p.returncode:
        print(log.read_text(errors='replace')[-2600:])
        raise RuntimeError('failed '+log.name)


def independent_flags(flags):
    result=[]
    i=0
    while i<len(flags):
        if flags[i]=='-Xclang' and flags[i+1] in ('-include-pch','-include'):
            if flags[i+2]!='-Xclang' or 'cmake_pch' not in flags[i+3]:
                raise ValueError('unexpected pch flags')
            i+=4
            continue
        if flags[i].startswith('-std=') or flags[i] in ('-Winvalid-pch','-fno-exceptions'):
            i+=1
            continue
        result.append(flags[i])
        i+=1
    return result


def build(a):
    stock=a.build.resolve(strict=True)
    out=a.output.resolve()
    prefix=a.priroda.resolve(strict=True)
    libs=a.libraries.resolve(strict=True)
    out.mkdir(exist_ok=a.reuse,parents=True)
    if out==stock or not (stock/'bin/clang-23').is_file(): raise ValueError('need a distinct stock 23 build')
    db=json.loads((stock/'compile_commands.json').read_bytes())
    row,=[e for e in db if e['file'].endswith('/llvm/lib/CodeGen/MachineScheduler.cpp')
         and e['output'].endswith('LLVMCodeGen.dir/MachineScheduler.cpp.o')]
    source=Path(row['file'])
    instrumented=modify(source.read_text())
    changed=out/source.name
    overlay=out/'overlay.json'
    mapping={'type':'file','name':str(source),'external-contents':str(changed)}
    obj=out/'MachineScheduler.cpp.o'
    header=ROOT/'llvm/ready_bridge.hpp'
    old=out/'ready_bridge.hpp'
    inputs=out/'original.json'
    original=json.dumps(row,sort_keys=True)
    same=(a.reuse and obj.is_file() and changed.is_file() and old.is_file() and
          inputs.is_file() and inputs.read_text()==original and changed.read_text()==instrumented
          and old.read_bytes()==header.read_bytes())
    flags=shlex.split(row['command'])
    if flags.count('-o')!=1 or flags.count(str(source))!=1 or '-ivfsoverlay' in flags:
        raise ValueError('unexpected compile database')
    flags[flags.index('-o')+1]=str(obj)
    if not same:
        changed.write_text(instrumented)
        old.write_bytes(header.read_bytes())
        overlay.write_text(json.dumps({'version':0,'use-external-names':False,'roots':[mapping]}))
        invoke([*flags,'-ivfsoverlay',overlay,'-I',out],stock,out/'scheduler.log')
        inputs.write_text(original)
    print('scheduler ready',flush=True)
    adapters=[]
    sanitizer=['-fsanitize=address,undefined','-fno-sanitize-recover=all',
               '-fno-omit-frame-pointer'] if a.sanitize_adapter else []
    for name in ('ready_bridge','gate','study','detached'):
        adapter=out/(name+'.o')
        line=independent_flags(flags)
        line[line.index(str(source))]=str(ROOT/'llvm'/(name+'.cpp'))
        line[line.index('-o')+1]=str(adapter)
        invoke([*line,'-std=c++20','-I',ROOT,'-I',prefix/'include',*sanitizer],stock,out/(name+'.log'))
        adapters.append(adapter)
    lib='lib/libLLVMCodeGen.a'
    archive=out/Path(lib).name
    shutil.copyfile(stock/lib,archive)
    invoke(['llvm-ar','rcs',archive,obj],out,out/'archive.log')
    if subprocess.check_output(['llvm-ar','t',archive])!=subprocess.check_output(['llvm-ar','t',stock/lib]):
        raise ValueError('archive membership changed')
    words=subprocess.check_output(['ninja','-t','commands','bin/clang-23'],cwd=stock,text=True)
    link=shlex.split(words.strip().splitlines()[-1])
    if link[:2]==[':','&&'] and link[-2:]==['&&',':']: link=link[2:-2]
    if link.count('-o')!=1 or link.count(lib)!=1 or '&&' in link:
        raise ValueError('unexpected linker line')
    link[link.index(lib)]=str(archive)
    link[link.index('-o')+1]=str(out/'clang-23')
    link[link.index(str(archive)):link.index(str(archive))]=[*adapters,
          libs/'libstx_priroda_stalls.a',libs/'libstx_priroda_dispatch.a',libs/'libstx_priroda.a']
    if a.sanitizer_resources:
        if not a.sanitize_adapter: raise ValueError('resource override requires sanitizer build')
        sanitizer+=['-resource-dir',a.sanitizer_resources.resolve(strict=True)]
    invoke([*link,*sanitizer],stock,out/'link.log')
    subprocess.run([out/'clang-23','--version'],check=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('build','priroda','libraries','output'): p.add_argument(key,type=Path)
    p.add_argument('--reuse',action='store_true',help='reuse only the unchanged probe object in a private output directory')
    p.add_argument('--sanitize-adapter',action='store_true',help='instrument ready_bridge.cpp and link sanitizer runtimes')
    p.add_argument('--sanitizer-resources',type=Path,help='matching Clang resource directory with runtimes')
    build(p.parse_args())
