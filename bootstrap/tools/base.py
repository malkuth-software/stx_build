"""Build the patched base: LLVM/Clang with the measured source fixes.

usage: base.py SOURCE SEED OUTPUT [--jobs N] [--lock FILE] [--order-file FILE]

SOURCE is an unedited LLVM source root (the one holding llvm/), SEED the
stock Ninja build made from it. Neither is written. OUTPUT/src is a clone
of SOURCE with every bootstrap/patches/*.diff applied in name order;
OUTPUT/tree is configured with the seed's own compilers and options and
builds every program the seed built, plus its resource headers. With
--order-file, Clang's own CLANG_ORDER_FILE option hands the file to ld64 as
-order_file at clang-23's first link; FILE.sha256 must hold its digest. The tree
drops in wherever tools/compiler.py and tools/rounds.py take the stock
build. OUTPUT/base.json records the digests of the diffs, of every file
they changed, and of the products.

A diff applies only with its context matching exactly (git apply, no
fuzz). A line offset left by an earlier diff in the same file is allowed
and recorded; anything else refuses the whole base. So does a configured
cache that differs from the seed's in anything but its own paths.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

ROOT=Path(__file__).resolve().parents[1]
PATCHES=ROOT/'patches'
sys.path.insert(0,str(Path(__file__).resolve().parent))
from rounds import OPTIONS

# Variables of the cache that name the host's own state rather than the
# configuration: they may differ between two configurations of one source.
VOLATILE=('CMAKE_CACHEFILE_DIR','CMAKE_HOME_DIRECTORY','_BINARY_DIR','_SOURCE_DIR',
          'CMAKE_INSTALL_NAME_TOOL','CMAKE_COMMAND','CMAKE_CPACK_COMMAND','CMAKE_CTEST_COMMAND')


def digest(p):
    with Path(p).open('rb') as f:
        return hashlib.file_digest(f,'sha256').hexdigest()


def refuse(msg):
    raise SystemExit('base.py refuses: '+msg)


def wait_lock(lock):
    # Nobody builds while someone measures.
    while lock and lock.exists(): time.sleep(30)


def cache(tree):
    out={}
    for line in (tree/'CMakeCache.txt').read_text().splitlines():
        m=re.match(r'^([^#/][^:=]*):([A-Z]+)=(.*)$',line)
        if m and m.group(2) not in ('INTERNAL','STATIC'): out[m.group(1)]=m.group(3)
    return out


def touched(diff):
    return [line[6:].strip() for line in diff.read_text().splitlines() if line.startswith('+++ b/')]


def apply(src,diffs):
    record=[]
    for d in diffs:
        names=touched(d)
        if not names: refuse(d.name+' changes no file')
        before={n:digest(src/n) for n in names}
        p=subprocess.run(['git','apply','--verbose',str(d)],cwd=src,capture_output=True,text=True)
        words=p.stdout+p.stderr
        if p.returncode or 'Rejected' in words or 'fuzz' in words.lower(): refuse(d.name+' does not apply:\n'+words)
        if sum('Applied patch' in l and 'cleanly' in l for l in words.splitlines())!=len(names): refuse(d.name+':\n'+words)
        after={n:digest(src/n) for n in names}
        if any(before[n]==after[n] for n in names): refuse(d.name+' left a file unchanged')
        record.append(dict(diff=d.name,sha256=digest(d),files=names,
                           offsets=[l.strip() for l in words.splitlines() if 'offset' in l]))
        print('applied',d.name,*names,flush=True)
    return record


def order_option(order):
    """The CMake option and digest for an ld64 order file, checked against FILE.sha256."""
    if order is None: return [],None
    order=order.resolve(strict=True)
    sidecar=Path(str(order)+'.sha256')
    if not sidecar.is_file(): refuse('no digest beside the order file: '+str(sidecar))
    want=sidecar.read_text().split()[0]
    if digest(order)!=want: refuse('the order file does not match its digest')
    return ['-DCLANG_ORDER_FILE='+str(order)],want


def ordered_link(tree,order):
    """clang-23's link command passes the order file to ld64."""
    words=subprocess.check_output(['ninja','-C',str(tree),'-t','commands','bin/clang-23'],text=True)
    return ('-Wl,-order_file,'+str(order)) in words.strip().splitlines()[-1]


def main(a):
    source=a.source.resolve(strict=True); seed=a.seed.resolve(strict=True); out=a.output.resolve()
    for p in (source,seed):
        if out==p or out.is_relative_to(p) or p.is_relative_to(out): refuse('output overlaps '+str(p))
    if out.exists(): refuse('use a new output directory')
    extra,order_sha=order_option(a.order_file)
    diffs=sorted(PATCHES.glob('*.diff'))
    if not diffs: refuse('no diffs in '+str(PATCHES))
    seedcache=cache(seed)
    cc,cxx=seedcache['CMAKE_C_COMPILER'],seedcache['CMAKE_CXX_COMPILER']
    out.mkdir(parents=True)
    src=out/'src'; tree=out/'tree'; temp=out/'tmp'; temp.mkdir()
    # APFS clones: the copy costs only the blocks the diffs rewrite.
    subprocess.run(['cp','-cR',str(source),str(src)],check=True)
    names=sorted({n for d in diffs for n in touched(d)})
    for n in names:
        if digest(src/n)!=digest(source/n): refuse('the clone differs from the source at '+n)
    applied=apply(src,diffs)
    patched={n:dict(before=digest(source/n),after=digest(src/n)) for n in names}
    env={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CCACHE_','CMAKE_','DYLD_')) and k not in (
        'CFLAGS','CXXFLAGS','LDFLAGS','CPATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','SDKROOT',
        'MACOSX_DEPLOYMENT_TARGET','LLVM_PROFILE_FILE','ARCHFLAGS','CCC_OVERRIDE_OPTIONS')}
    env.update(CC=cc,CXX=cxx,LC_ALL='C',TZ='UTC',TMPDIR=str(temp),SOURCE_DATE_EPOCH='1767225600',
               ZERO_AR_DATE='1',PYTHONDONTWRITEBYTECODE='1')
    wait_lock(a.lock)
    with (out/'configure.log').open('wb') as log:
        subprocess.run(['cmake','-G','Ninja','-S',str(src/'llvm'),'-B',str(tree),*OPTIONS,*extra],
                       cwd=out,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
    mine=cache(tree)
    differ=[]
    for k in sorted(set(mine)|set(seedcache)):
        x=seedcache.get(k); y=mine.get(k)
        if x==y or any(v in k for v in VOLATILE): continue
        if k=='CLANG_ORDER_FILE' and extra and y==str(a.order_file.resolve()): continue
        if x is not None and y is not None and y==x.replace(str(seed),str(tree)).replace(str(source),str(src)): continue
        differ.append((k,x,y))
    if differ: refuse('configuration differs from the seed:\n'+'\n'.join(map(str,differ[:40])))
    log=[l.split('\t')[3] for l in (seed/'.ninja_log').read_text().splitlines()[1:]]
    targets=sorted({p for p in log if p.startswith('bin/') and '/' not in p[4:]})+['clang-resource-headers']
    wait_lock(a.lock)
    begin=time.time()
    with (out/'build.log').open('wb') as log:
        p=subprocess.run(['nice','-n','5','ninja','-C',str(tree),'-j',str(a.jobs),*targets],
                         cwd=out,env=env,stdout=log,stderr=subprocess.STDOUT)
    if p.returncode: refuse('the build failed; see '+str(out/'build.log'))
    if extra and not ordered_link(tree,a.order_file.resolve()): refuse('clang-23 was linked without the order file')
    products={t:digest(tree/t) for t in targets if (tree/t).is_file() and not (tree/t).is_symlink()}
    record=dict(source=str(source),seed=str(seed),compilers=[cc,cxx],options=OPTIONS,targets=targets,
                diffs=applied,files=patched,products=products,build_seconds=round(time.time()-begin,1),
                order_file=str(a.order_file.resolve()) if extra else None,order_sha256=order_sha)
    (out/'base.json').write_text(json.dumps(record,indent=1,sort_keys=True)+'\n')
    shutil.rmtree(temp)
    print('base',tree,'clang-23',products.get('bin/clang-23'),flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    for k in ('source','seed','output'): p.add_argument(k,type=Path)
    p.add_argument('--jobs',type=int,default=8)
    p.add_argument('--lock',type=Path,help='a measurement lock: configure and build wait while it exists')
    p.add_argument('--order-file',type=Path,help='an ld64 order file for clang-23, with FILE.sha256 beside it')
    main(p.parse_args())
