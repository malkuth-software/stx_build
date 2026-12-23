"""Two clean, concurrent self-builds using a per-Clang-process counter launcher."""
from pathlib import Path
from datetime import datetime,timezone
import os,sys,shutil,json,time,subprocess,hashlib
from rounds import require,write,digest,TARGETS,OPTIONS,JOBS,stamp

def setup(root,source,work,label,stage):
    compiler=root/f'round-{stage}/tree/bin/clang-23'
    saved=json.loads((root/f'round-{stage}/run.json').read_bytes())
    case=work/label
    case.mkdir()
    driver=case/'driver'
    binary=driver/'bin'
    binary.mkdir(parents=True)
    mirror=binary/'clang-23'
    shutil.copy2(compiler,mirror)
    sha=digest(mirror)
    require(sha==saved['products']['clang-23'],'driver mismatch')
    for name in ('clang','clang++'): (binary/name).symlink_to('clang-23')
    (driver/'lib').symlink_to((root/'driver/lib').resolve(),target_is_directory=True)
    tmp=case/'tmp'
    tmp.mkdir()
    env={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CCACHE_','CMAKE_','DYLD_')) and
         k not in ('CFLAGS','CXXFLAGS','LDFLAGS','CPATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','SDKROOT',
                   'MACOSX_DEPLOYMENT_TARGET','LLVM_PROFILE_FILE','ARCHFLAGS','CCC_OVERRIDE_OPTIONS')}
    env.update(CC=str(binary/'clang'),CXX=str(binary/'clang++'),LC_ALL='C',TZ='UTC',
               TMPDIR=str(tmp),SOURCE_DATE_EPOCH='1767225600',ZERO_AR_DATE='1',
               NINJA_STATUS='[%f/%t %e] ',PYTHONDONTWRITEBYTECODE='1')
    build=case/'tree'
    tool=work/'measure'
    launcher=[f'-DCMAKE_{lang}_COMPILER_LAUNCHER={tool}' for lang in ('C','CXX')]
    opts=[*OPTIONS,*launcher]
    with (case/'configure.log').open('wb') as log:
        subprocess.run(['cmake','-G','Ninja','-S',source/'llvm','-B',build,*opts],
                       cwd=case,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
    db=(build/'compile_commands.json').read_text()
    require('ccache ' not in db and '-ivfsoverlay' not in db,'unexpected compile flags')
    normalized=db.replace(str(case),'@BUILD_ROOT@')
    ident=hashlib.sha256(normalized.encode()).hexdigest()
    require((build/'build.ninja').read_text().count(str(tool))==len(json.loads(db)),'missing measurement launcher')
    write(case/'metadata.json',dict(driver_sha256=sha,commands=len(json.loads(db)),command_digest=ident))
    print(label,sha,ident,flush=True)
    return env,ident

def build(root,work,source):
    require(shutil.disk_usage(work).free>9*2**30,'low disk')
    env={}
    keys=[]
    for label,stage in [('v1',1),('v2',2)]:
        env[label],ident=setup(root,source,work,label,stage)
        keys.append(ident)
    require(keys[0]==keys[1],'builds differ')
    active={}
    start={}
    handles={}
    for label in ('v1','v2'):
        case=work/label
        handles[label]=(case/'build.log').open('wb')
        start[label]=time.monotonic_ns()
        active[label]=subprocess.Popen(['nice','-n','5','ninja','-C',case/'tree','-j',str(JOBS),*TARGETS],
              cwd=case,env=env[label],stdout=handles[label],stderr=subprocess.STDOUT)
    write(work/'started.json',dict(utc=stamp(),pids={k:p.pid for k,p in active.items()},
                                   offset_ns=start['v2']-start['v1'],jobs_each=JOBS,targets=TARGETS))
    print(stamp(),'started both',flush=True)
    status={}
    while active:
        for label,p in list(active.items()):
            if p.poll() is None: continue
            record=dict(elapsed_ns=time.monotonic_ns()-start[label],status=p.returncode,utc=stamp())
            write(work/label/'stop.json',record)
            handles[label].close()
            status[label]=p.returncode
            del active[label]
            print(label,record,flush=True)
        time.sleep(.05)
    require(not any(status.values()),'at least one build failed')

if __name__=='__main__':
    root=Path(sys.argv[1]).resolve()
    build(root,root/'pmu',Path(sys.argv[2]).resolve(strict=True))
