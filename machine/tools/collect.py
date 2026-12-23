"""Record private measurements on one isolated LLVM 23 macOS build worker."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
from corpus import ARCHES, UNITS, cg, env, digest


def check(value,why):
    if not value:
        raise ValueError(why)


def sources(folder):
    data=json.loads((folder/'index.json').read_bytes())
    expected=[(a,u) for u in UNITS for a in ARCHES]
    check([(r['arch'],r['source']) for r in data]==expected,'unexpected manifest')
    for i,record in enumerate(data):
        name=f"{i//len(ARCHES):02}-{record['arch']}.bc"
        check(record['file']==name and record['digest']==digest(folder/name),'input changed')
    return data


def object_info(path):
    listing=subprocess.check_output(['llvm-objdump','-d','--no-show-raw-insn',path])
    # Count disassembly lines separately from bytes and dynamic execution.
    instructions=re.findall(rb'^\s*[\da-f]+:\s+(\S+)',listing,flags=re.M)
    check(instructions,'no instructions')
    return dict(object_sha=digest(path),disassembly_sha=hashlib.sha256(listing).hexdigest(),
                instructions=len(instructions),size=path.stat().st_size)


def collect(a):
    jobs=sources(a.corpus)
    out=a.out
    out.mkdir(parents=True,exist_ok=a.resume)
    compilers=dict(stock=digest(a.stock),probe=digest(a.probe))
    config=out/'setup.json'
    if config.exists():
        check(json.loads(config.read_bytes())==compilers,'changed compiler')
    else:
        config.write_text(json.dumps(compilers))
    for job in jobs[:a.units*len(ARCHES)]:
        check(shutil.disk_usage(out).free>3<<30,'low scratch space')
        stem=job['file'][:-3]
        report=out/(stem+'.json')
        if report.exists():
            check(json.loads(report.read_bytes())['input']==job,'changed unit')
            continue
        row=dict(input=job)
        result=out/'result.o'
        diagnostics=out/'diagnostics.log'
        for mode in ('stock','detail','trial'):
            tool=a.stock if mode=='stock' else a.probe
            cmd=cg(tool,job,a.corpus,result)
            with diagnostics.open('wb') as err:
                p=subprocess.run(cmd,env=env(mode,job['arch']),timeout=500,check=False,stderr=err)
            check(p.returncode==0,'verifier or code generation failed for '+stem+' '+mode)
            other=[]
            count=0
            with diagnostics.open('rb') as src,gzip.open(out/(stem+'.'+mode+'.jsonl.gz'),'wb',compresslevel=1) as dest:
                for line in src:
                    if line.startswith(b'PRIRODA '):
                        dest.write(line[8:])
                        count+=1
                    else:
                        other.append(line)
            row[mode]=object_info(result)
            row[mode]['regions']=count
            if mode=='stock':
                reference=other
                check(count==0,'instrumented baseline')
            else:
                check(reference==other,'unexpected diagnostic difference')
                check(count>0,'missing telemetry')
        check(row['detail']==dict(row['stock'],regions=row['detail']['regions']),'observer changed object')
        check(row['trial']['regions']==row['detail']['regions'],'unmatched regions')
        report.write_text(json.dumps(row,indent=2)+'\n')
        print(stem,row['detail']['regions'],row['stock']['instructions'],row['trial']['instructions'],flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('stock','probe','corpus','out'):
        p.add_argument(key,type=Path)
    p.add_argument('--units',type=int,default=len(UNITS),choices=range(1,len(UNITS)+1))
    p.add_argument('--resume',action='store_true')
    collect(p.parse_args())
