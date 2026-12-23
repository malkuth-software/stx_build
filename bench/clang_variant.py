#!/usr/bin/env python3
"""Recompile Basic implementations after confirming the layout headers are identical.

Supply a completed build that already uses the combined diagnostic overlay.
The alternate overlay may change Diagnostic.cpp and SourceManager.cpp. The original archives
remain read-only. Output files and build diagnostics are kept in a fresh tree.
"""
from pathlib import Path
import argparse
import json
import shlex
import shutil
import subprocess
from clang_blocks import link_args


def mapping(path):
    data=json.loads(path.read_bytes())
    if data['version']!=0 or data['use-external-names']:
        raise ValueError('expected the generated flat overlay')
    return {r['name']:Path(r['external-contents']) for r in data['roots'] if r['type']=='file'}


def run(a):
    build=a.build.resolve()
    out=a.output.resolve()
    original=a.original.resolve()
    trial=a.trial.resolve()
    old=mapping(original)
    new=mapping(trial)
    changed=[k for k in new if k not in old or old[k].read_bytes()!=new[k].read_bytes()]
    units=('/lib/Basic/Diagnostic.cpp','/lib/Basic/SourceManager.cpp')
    if not old.keys()<=new.keys() or not changed or any(not k.endswith(units) for k in changed):
        raise ValueError('rebuild the compiler if any header changes')
    db=json.loads((build/'compile_commands.json').read_bytes())
    out.mkdir(parents=True,exist_ok=False)
    objects=[]
    with (out/'compile.log').open('w') as err:
        for file in changed:
            name=Path(file).name+'.o'
            entry,=[e for e in db if e['file']==file and e['output'].endswith('obj.clangBasic.dir/'+name)]
            command=shlex.split(entry['command'])
            if command.count(str(original))!=1 or command.count('-o')!=1:
                raise ValueError('unmatched overlay or missing output')
            obj=out/name
            command[command.index(str(original))]=str(trial)
            command[command.index('-o')+1]=str(obj)
            subprocess.run(command,cwd=entry['directory'],check=True,stderr=err,timeout=480)
            objects.append(obj)
    line=subprocess.check_output(['ninja','-C',build,'-t','commands','bin/clang-23'],text=True)
    link=out/'link.txt'
    link.write_text(line.strip().splitlines()[-1]+'\n')
    args=link_args(build,link)
    lib='lib/libclangBasic.a'
    if args.count(lib)!=1: raise ValueError('expected one static Clang Basic archive')
    replacement=out/'libclangBasic.a'
    shutil.copyfile(build/lib,replacement)
    subprocess.run(['llvm-ar','rcs',replacement,*objects],check=True)
    members=subprocess.check_output(['llvm-ar','t',replacement])
    if members!=subprocess.check_output(['llvm-ar','t',build/lib]):
        raise ValueError('archive membership or order changed')
    args[args.index(lib)]=str(replacement)
    args[args.index('-o')+1]=str(out/'clang-23')
    with (out/'link.log').open('w') as err:
        subprocess.run(args,cwd=build,check=True,stderr=err,timeout=360)
    subprocess.run([out/'clang-23','--version'],check=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    for arg in ['build','original','trial','output']:
        parser.add_argument(arg,type=Path)
    run(parser.parse_args())
