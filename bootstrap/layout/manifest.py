"""manifest.py WORK ROUND OUT | compare A.json B.json

manifest: SHA-256 of every Ninja output of WORK/ROUND/tree, named as tools/rounds_cmp.py names
them (relative to WORK/tree), so a tree can be deleted and still be compared byte for byte.
compare: outputs in either manifest, and those that differ."""
import hashlib,json,sys
from pathlib import Path

def manifest(work,rnd,out):
    W=Path(work).resolve(); t=W/rnd/'tree'; names=set()
    for line in (t/'.ninja_log').read_text().splitlines()[1:]:
        p=Path(line.split('\t')[3])
        names.add(str(p.relative_to(W/'tree')) if p.is_absolute() else str(p))
    d={}
    for x in sorted(names):
        p=t/x
        if p.is_symlink(): d[x]='link:'+str(p.readlink())
        elif not p.exists(): d[x]='missing'
        else:
            with p.open('rb') as f: d[x]=hashlib.file_digest(f,'sha256').hexdigest()
    Path(out).write_text(json.dumps(d,indent=0,sort_keys=True))
    print(rnd,'outputs',len(d),'clang-23',d.get('bin/clang-23'))

def compare(a,b):
    A=json.loads(Path(a).read_text()); B=json.loads(Path(b).read_text())
    differ=[x for x in sorted(set(A)|set(B)) if A.get(x)!=B.get(x)]
    print(json.dumps(dict(outputs=len(set(A)|set(B)),different=len(differ),
                          objects_different=sum(x.endswith('.o') for x in differ),first=differ[:5])))

if __name__=='__main__':
    if sys.argv[1]=='compare': compare(*sys.argv[2:4])
    else: manifest(*sys.argv[1:4])
