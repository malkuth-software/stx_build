"""Check the source counterfactual against the original LLVM header on the build worker."""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
from collect import check
from corpus import flags,digest
from reload import overlay

ROOT=Path(__file__).resolve().parents[1]


def control(a):
    build=a.build.resolve(strict=True)
    out=a.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    config=build/'bin/llvm-config'
    original=Path(subprocess.check_output([config,'--includedir'],text=True).strip())/'llvm/ADT/SmallVector.h'
    variant=overlay(build,out)
    copy=out/'untouched'
    copy.mkdir()
    (copy/original.name).write_bytes(original.read_bytes())
    identity=copy/'identity.json'
    mapping={'type':'file','name':str(original),'external-contents':str(copy/original.name)}
    identity.write_text(json.dumps({'version':0,'use-external-names':False,'roots':[mapping]}))
    # Reproduce both original bitcode inputs with the VFS overlay present.
    # Output is private because bitcode carries machine paths.
    tree=json.loads((build/'compile_commands.json').read_bytes())
    verified=[]
    for job in json.loads((a.corpus/'index.json').read_bytes()):
        if job['source'] not in ('Serialization/ASTWriter.cpp','Sema/SemaLookup.cpp'): continue
        row,=[r for r in tree if r['file'].endswith('/clang/lib/'+job['source'])]
        dest=out/job['file']
        cmd=[build/'bin/clang-23','-resource-dir',build/'lib/clang/23','-ivfsoverlay',identity,
             *flags(row,job['arch']),'-o',dest]
        subprocess.run(cmd,check=True,cwd=build,timeout=600)
        check(digest(dest)==job['digest'],'VFS control changed input')
        verified.append(job['file'])
    cxx=shlex.split(subprocess.check_output([config,'--cxxflags'],text=True))
    link=shlex.split(subprocess.check_output([config,'--link-static','--ldflags','--libs','Support',
                                             '--system-libs'],text=True))
    args=[arg for arg in cxx if not arg.startswith('-std=')]
    data=dict(same_input=verified,tests={})
    for name,vfs in (('untouched',identity),('carry_size',variant)):
        binary=out/(name+'-test')
        compile_args=[a.cxx,'-std=c++20','-O2','-g','-fsanitize=address,undefined',
                      '-fno-sanitize-recover=all','-fno-omit-frame-pointer','-ivfsoverlay',vfs,*args,
                      ROOT/'tests/small_vector.cpp',*link,'-o',binary]
        subprocess.run(compile_args,check=True,timeout=300)
        env=dict(os.environ,ASAN_OPTIONS='detect_leaks=1:halt_on_error=1',
                 UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
        data['tests'][name]=json.loads(subprocess.check_output([binary],env=env,timeout=60))
    check(data['tests']['untouched']==data['tests']['carry_size'],'test count mismatch')
    (out/'reload-check.json').write_text(json.dumps(data,indent=2)+'\n')
    print(data)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for arg in ('build','corpus','out'):
        p.add_argument(arg,type=Path)
    p.add_argument('--cxx',default='clang++')
    control(p.parse_args())
