"""Build matched executable comparisons from Arm64 codegen on a macOS worker.

Replace identical archive members in two *private copies* of a trusted
static LLVM tree's libraries. The driver, backend and all other objects
are identical across the pair. No live scheduling hooks are linked.
"""
import argparse
from collections import defaultdict
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
from tempfile import TemporaryDirectory

from build_probe import invoke
from collect import sources,check
from corpus import cg,digest,env


def members(build,jobs):
    db=json.loads((build/'compile_commands.json').read_bytes())
    result=defaultdict(list)
    for job in jobs:
        row,=[r for r in db if r['file'].endswith('/clang/lib/'+job['source'])]
        obj=Path(row['output'])
        group=re.fullmatch(r'obj\.(clang\w+)\.dir',obj.parent.name)
        check(group and obj.name==Path(job['source']).name+'.o','review build member')
        result['lib/lib'+group[1]+'.a'].append((obj.name,job))
    return result


def archive(build,lib,entries,temp,out):
    original=build/lib
    saved=temp/Path(lib).name
    names=subprocess.check_output(['llvm-ar','t',original],text=True).splitlines()
    paths=[]
    for member,job in entries:
        check(names.count(member)==1,'ambiguous object name')
        paths.append(out/member)
    shutil.copyfile(original,saved)
    invoke(['llvm-ar','rcs',saved,*paths],temp,out/'archive.log')
    current=subprocess.check_output(['llvm-ar','t',saved],text=True).splitlines()
    check(names==current,'archive order changed')
    for name,job in entries:
        actual=subprocess.check_output(['llvm-ar','p',saved,name])
        check(hashlib.sha256(actual).hexdigest()==digest(out/name),'wrong object in archive')
    return saved


def link(build,libraries,out):
    words=subprocess.check_output(['ninja','-t','commands','bin/clang-23'],cwd=build,text=True)
    args=shlex.split(words.strip().splitlines()[-1])
    if args[:2]==[':','&&'] and args[-2:]==['&&',':']: args=args[2:-2]
    check(args.count('-o')==1 and '&&' not in args,'review linker command')
    tool=out/'clang-23'
    args[args.index('-o')+1]=str(tool)
    with TemporaryDirectory(dir=out) as staging:
        for lib,entries in libraries.items():
            check(args.count(lib)==1,'review static link')
            args[args.index(lib)]=archive(build,lib,entries,Path(staging),out)
        invoke(args,build,out/'link.log')
    version=subprocess.check_output([tool,'--version'],text=True).splitlines()[0]
    check('23.1.7' in version,'unexpected Clang version')
    return tool


def build_pair(a):
    a.out.mkdir(parents=True,exist_ok=a.resume)
    build=a.build.resolve(strict=True)
    stock=build/'bin/clang-23'
    table=json.loads((a.selection/'setup.json').read_bytes())
    check(digest(a.probe)==table['probe'],'changed probe')
    check(digest(stock)==table['reference']['stock'],'changed compiler')
    jobs=[j for j in sources(a.corpus) if j['arch']=='arm64']
    libraries=members(build,jobs)
    manifest=dict(units=len(jobs),tools={},changed=0)
    for mode in ('stock','selected'):
        out=(a.out/mode).resolve()
        out.mkdir(exist_ok=a.resume)
        compiler=stock if mode=='stock' else a.probe
        for lib,entries in libraries.items():
            for name,job in entries:
                check(shutil.disk_usage(out).free>4<<30,'low space')
                stem=job['file'][:-3]
                base=json.loads((a.capture/(stem+'.json')).read_bytes())
                chosen=json.loads((a.selection/(stem+'.json')).read_bytes())
                check(job==base['input']==chosen['input'],'changed input')
                e=env(mode,'arm64')
                e['STX_REGIONS']=chosen['mask'] if mode=='selected' else ''
                obj=out/name
                expected=base['stock'] if mode=='stock' else chosen['selected']
                if not obj.exists() or digest(obj)!=expected['object_sha']:
                    cmd=cg(compiler,job,a.corpus,obj,verify=False)
                    p=subprocess.run(cmd,capture_output=True,timeout=600,env=e)
                    check(p.returncode==0 and not p.stderr,'unexpected compilation diagnostic')
                check(digest(obj)==expected['object_sha'],'unverified object')
                if mode=='selected':
                    manifest['changed']+=int(expected['object_sha']!=base['stock']['object_sha'])
                print(mode,stem,'verified',flush=True)
        result=link(build,libraries,out)
        manifest['tools'][mode]=digest(result)
    check(len(set(manifest['tools'].values()))==2,'identical executables')
    manifest['stock']=digest(stock)
    (a.out/'identity.json').write_text(json.dumps(manifest,indent=2)+'\n')
    print('matched executables, differing objects',manifest['changed'])


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for arg in ('build','probe','corpus','capture','selection','out'):
        p.add_argument(arg,type=Path)
    p.add_argument('--resume',action='store_true')
    build_pair(p.parse_args())
