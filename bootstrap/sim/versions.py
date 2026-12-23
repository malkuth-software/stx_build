"""Generate every version of the workload from one set of optimized bitcode.

Run after the workload's libraries have been built through cxx.py. Each
version replays only code generation, then the same archive and link lines.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import sys

HERE=Path(__file__).resolve().parent
# What each version lets the private compiler do.
VERSIONS={
    'stock':{},
    'all':dict(STX_SHAPING='on',STX_READY='live'),
    'machine':dict(STX_SHAPING='demands',STX_READY='live'),
    'windows':dict(STX_SHAPING='windows'),
    'branches':dict(STX_SHAPING='branches'),
    'sinking':dict(STX_SHAPING='sinking'),
    # LLVM schedules generic Arm64 again after register allocation, with a
    # model of one in-order core and no regard for our price.
    'all-final':dict(STX_SHAPING='on',STX_READY='live'),
    'stock-final':{},
}
FLAGS={
    'all-final':['-mllvm','-enable-post-misched=false'],
    'stock-final':['-mllvm','-enable-post-misched=false'],
}


def call(args,**options):
    # Every compile and link waits for the machine's shared job limit.
    if 'SLOT_DIR' in os.environ: args=[sys.executable,'-B',HERE/'slot.py',*args]
    p=subprocess.run([str(x) for x in args],capture_output=True,text=True,**options)
    if p.returncode: raise SystemExit(f'FAILED {shlex.join(map(str,args))[-900:]}\n{p.stderr[-2500:]}')
    return p.stdout


def archives(build,targets):
    out={}
    for line in call(['ninja','-t','commands',*targets],cwd=build).splitlines():
        for part in line.split('&&'):
            words=shlex.split(part) if ' lib/lib' in part and '.a ' in part else []
            if len(words)>3 and words[0].endswith('ar') and 'q' in words[1]: out[words[2]]=words[3:]
    return out


def make(a,version,settings,compiler,libraries,pool):
    out=a.out/version
    if out.exists(): shutil.rmtree(out)
    records=out/'records'
    records.mkdir(parents=True)
    env={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
    env.update(settings,STX_NESTED=str(a.out/'empty.bin'),STX_SHAPE_STATS=str(records))

    def generate(name):
        made=out/name
        made.parent.mkdir(parents=True,exist_ok=True)
        source=a.build/(name+'.bc')
        if not source.exists():
            shutil.copyfile(a.build/name,made)
            return
        flags=(a.build/(name+'.flags')).read_text().split()
        call([*compiler,*flags,*FLAGS.get(version,()),'-w','-Xclang','-disable-llvm-passes','-c',source,'-o',made],env=env)
    names=sorted({x for objects in libraries.values() for x in objects})+[a.driver]
    list(pool.map(generate,names))
    for library,objects in libraries.items():
        (out/library).parent.mkdir(parents=True,exist_ok=True)
        call([a.ar,'qcs',library,*objects],cwd=out)
    call([*a.link,a.driver,'-Wl,--start-group',*libraries,'-Wl,--end-group',*a.after,'-o','program'],cwd=out)
    for library in libraries: (out/library).unlink()
    print(version,(out/'program').stat().st_size,flush=True)


def main(a):
    a.build=a.build.resolve(strict=True)
    a.out=a.out.resolve()
    a.out.mkdir(parents=True,exist_ok=True)
    a.link,a.after=shlex.split(a.link),shlex.split(a.after)
    (a.out/'empty.bin').write_bytes(struct.pack('<QQQ',0x535458424f4f5401,1,80)+bytes(56))
    compiler=shlex.split(os.environ['CXX_REAL'])+shlex.split(os.environ['CXX_FLAGS'])
    libraries=archives(a.build,a.target)
    with ThreadPoolExecutor(a.jobs) as pool:
        for name in a.versions.split(','): make(a,name,VERSIONS[name],compiler,libraries,pool)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('build',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--driver',required=True,help='object of the driver, relative to the build')
    p.add_argument('--target',action='append',required=True,help='library target, repeatable')
    p.add_argument('--versions',default=','.join(VERSIONS))
    p.add_argument('--link',required=True,help='compiler and flags for the static link')
    p.add_argument('--after',default='',help='libraries that follow the workload')
    p.add_argument('--ar',default='llvm-ar')
    p.add_argument('--jobs',type=int,default=2)
    main(p.parse_args())
