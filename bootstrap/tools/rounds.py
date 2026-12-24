"""Three fresh, path-identical Clang builds on an isolated macOS worker."""
import argparse
from datetime import datetime,timezone
import hashlib
import json
import os
from pathlib import Path
import resource
import shutil
import subprocess
import time

TARGETS=('clang','llc','lld','clang-resource-headers')
JOBS=4
OPTIONS=(
    '-DCMAKE_BUILD_TYPE=Release','-DLLVM_ENABLE_PROJECTS=clang;lld',
    '-DLLVM_TARGETS_TO_BUILD=AArch64;X86','-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG',
    '-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG','-DLLVM_ENABLE_ASSERTIONS=OFF',
    '-DLLVM_INCLUDE_BENCHMARKS=OFF','-DLLVM_INCLUDE_EXAMPLES=OFF',
    '-DLLVM_ENABLE_LIBXML2=OFF','-DLLVM_ENABLE_ZSTD=OFF','-DLLVM_ENABLE_ZLIB=OFF',
    '-DLLVM_PARALLEL_LINK_JOBS=1','-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
    '-DLLVM_ENABLE_WERROR=OFF','-DCLANG_ENABLE_STATIC_ANALYZER=ON',
    '-DLLVM_ENABLE_BINDINGS=OFF','-DLLVM_CCACHE_BUILD=OFF',
)


def digest(p):
    with p.open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()


def require(flag,msg):
    if not flag:
        raise RuntimeError(msg)


def write(path,data):
    path.write_text(json.dumps(data,indent=2,sort_keys=True)+'\n')


def stamp():
    return datetime.now(timezone.utc).isoformat(timespec='seconds')


def main(a):
    root=a.work.resolve()
    root.mkdir(parents=True,exist_ok=True)
    require(shutil.disk_usage(root).free>7*2**30,'low disk space')
    stage=a.stage
    saved=root/('round-'+str(stage))
    src=a.source.resolve(strict=True)
    seed=a.seed.resolve(strict=True)
    build=root/'tree'
    require(not saved.exists() and not build.exists(),'use a clean build location')
    saved.mkdir()
    previous=root/'round-1'
    if stage==1:
        compiler=seed/'bin/clang-23'
    elif stage==2:
        compiler=a.candidate.resolve(strict=True)
        require((previous/'run.json').is_file(),'missing first build')
        require((root/'feedback/index.bin').is_file(),'missing nested costs')
    else:
        compiler=root/'round-2/tree/bin/clang-23'
        require((root/'round-2/run.json').is_file(),'missing second build')
    driver=root/'driver'
    bin_dir=driver/'bin'
    temp=root/'tmp'
    temp.mkdir(exist_ok=True)
    if stage==1:
        bin_dir.mkdir(parents=True)
        (driver/'lib').symlink_to(seed/'lib',target_is_directory=True)
        for name in ('clang','clang++'):
            (bin_dir/name).symlink_to('clang-23')
    require((driver/'lib').resolve()==(seed/'lib').resolve(),'resource tree changed')
    # A fresh inode is needed for each signed Mach-O executable.
    launcher=bin_dir/'clang-23'
    staging=bin_dir/('incoming-'+str(stage))
    require(not staging.exists() and not launcher.is_symlink(),'invalid driver staging')
    shutil.copy2(compiler,staging)
    os.replace(staging,launcher)
    sha=digest(launcher)
    require(sha==digest(compiler),'unexpected driver')
    if stage==3:
        expected=json.loads((root/'round-2/run.json').read_bytes())['products']['clang-23']
        require(sha==expected,'round 3 must run the actual product of round 2')
    env=dict(os.environ)
    for k in list(env):
        if k.startswith(('STX_','CCACHE_','CMAKE_','DYLD_')) or k in (
            'CFLAGS','CXXFLAGS','LDFLAGS','CPATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','SDKROOT',
            'MACOSX_DEPLOYMENT_TARGET','LLVM_PROFILE_FILE','ARCHFLAGS','CCC_OVERRIDE_OPTIONS'):
            env.pop(k)
    env.update(CC=str(bin_dir/'clang'),CXX=str(bin_dir/'clang++'),LC_ALL='C',TZ='UTC',
               TMPDIR=str(temp),SOURCE_DATE_EPOCH='1767225600',ZERO_AR_DATE='1',
               NINJA_STATUS='[%f/%t %e] ',PYTHONDONTWRITEBYTECODE='1')
    version=subprocess.check_output([launcher,'--version'],env=env,text=True)
    require('23.1.7' in version and 'arm64-apple' in version,'wrong bootstrap compiler')
    print(stamp(),'round',stage,'driver',sha,version.splitlines()[0],flush=True)
    if stage==2:
        stats=saved/'configure-counters'
        stats.mkdir()
        env.update(STX_READY='live',STX_NESTED=str(root/'feedback/index.bin'),
                   STX_SHAPING=a.shaping,STX_SHAPE_STATS=str(stats))
    order=None
    if a.order_file is not None:
        # Clang's own option: ld64 gets -order_file at clang-23's link (base.py --order-file).
        order=a.order_file.resolve(strict=True)
        require(digest(order)==Path(str(order)+'.sha256').read_text().split()[0],'order file does not match its digest')
    config=['cmake','-G','Ninja','-S',src/'llvm','-B',build,*OPTIONS,*(['-DCLANG_ORDER_FILE='+str(order)] if order else [])]
    begin=time.monotonic_ns()
    with (saved/'configure.log').open('wb') as log:
        subprocess.run(config,cwd=root,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
    cfg_ns=time.monotonic_ns()-begin
    database=build/'compile_commands.json'
    rows=json.loads(database.read_bytes())
    require(len(rows)>1000 and not any('-ivfsoverlay' in r['command'] or 'ccache ' in r['command']
                                      for r in rows),'unexpected build graph')
    sig=digest(database)
    if stage!=1:
        base=json.loads((previous/'run.json').read_bytes())
        require(base['commands_sha256']==sig,'compiler commands changed')
    if stage==2:
        stats=saved/'counters'
        stats.mkdir()
        env['STX_SHAPE_STATS']=str(stats)
    cmd=['ninja','-C',build,'-j',str(JOBS),*TARGETS]
    meta=dict(stage=stage,driver_sha256=sha,version=version.splitlines()[0],jobs=JOBS,targets=TARGETS,
              options=OPTIONS,configure_ns=cfg_ns,commands=len(rows),commands_sha256=sig,
              start=stamp(),load_before=os.getloadavg(),source_date_epoch=int(env['SOURCE_DATE_EPOCH']),
              order_sha256=digest(order) if order else None)
    write(saved/'start.json',meta)
    print(meta['start'],'ninja -C tree -j',JOBS,*TARGETS,'database',sig,flush=True)
    with (saved/'build.log').open('wb') as log:
        prior=resource.getrusage(resource.RUSAGE_CHILDREN)
        start=time.monotonic_ns()
        p=subprocess.run(cmd,cwd=root,env=env,stdout=log,stderr=subprocess.STDOUT)
        duration=time.monotonic_ns()-start
        final=resource.getrusage(resource.RUSAGE_CHILDREN)
    meta.update(ninja_ns=duration,end=stamp(),load_after=os.getloadavg(),status=p.returncode,
                children_user_s=final.ru_utime-prior.ru_utime,children_system_s=final.ru_stime-prior.ru_stime)
    write(saved/'stop.json',meta)
    require(p.returncode==0,'complete build failed')
    log=(build/'.ninja_log').read_text().splitlines()[1:]
    objects=[s.split('\t') for s in log if s.split('\t')[3].endswith('.o')]
    meta['object_count']=len(objects)
    meta['object_work_ms']=sum(int(s[1])-int(s[0]) for s in objects)
    meta['ninja_rows']=len(log)
    meta['products']={key:digest(build/'bin'/key) for key in ('clang-23','llc','lld')}
    for key in ('clang-23','llc','ld.lld'):
        target=build/'bin'/key
        if key=='ld.lld' and not target.exists(): continue
        with (saved/(key+'.version')).open('wb') as dest:
            subprocess.run([target,'--version'],check=True,env=env,stdout=dest,stderr=subprocess.STDOUT)
    build.rename(saved/'tree')
    write(saved/'run.json',meta)
    print('complete',stage,duration/1e9,meta['object_count'],meta['products'],flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('stage',type=int,choices=(1,2,3))
    for k in ('source','seed','work'): p.add_argument(k,type=Path)
    p.add_argument('--candidate',type=Path)
    p.add_argument('--order-file',type=Path,help='an ld64 order file for clang-23 (FILE.sha256 beside it), in every round')
    p.add_argument('--shaping',default='on',choices=('on','reorder','sinking','windows','branches','demands'),
                   help='STX_SHAPING for the second round (METHOD.md); d is demands')
    main(p.parse_args())
