"""Two private experiments on Clang source. No source tree or installed file is written.

1. Ask LLVM to consult its own alias analysis during x86 machine scheduling.
2. Reuse the in-bounds length in SmallVector's trivial-element push_back.
Generate a private header overlay from the installed matching LLVM sources.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import shlex
import subprocess

from collect import sources,check,object_info
from corpus import flags,cg,env
from survey import stream,refs


def change(header):
    # Require the exact upstream pattern and leave the slow path alone.
    anchor='  void push_back(ValueParamT Elt) {'
    start=header.index(anchor)
    end=header.index('\n  }',start)
    body=header[start:end]
    check(body.count('this->size()')==2 and 'growAndPushBack(Elt)' in body and
          body.count('std::memcpy')==1 and body.count('this->set_size(')==1 and
          body.index('std::memcpy')<body.index('this->set_size('),'review header revision')
    index=body.index('\n')
    changed=body[:index]+'\n    const size_t PriorSize = this->size();'
    changed+=body[index:].replace('this->size()','PriorSize')
    return header[:start]+changed+header[end:]


def overlay(build,folder):
    source=subprocess.check_output([build/'bin/llvm-config','--includedir'],text=True).strip()
    original=Path(source)/'llvm/ADT/SmallVector.h'
    variant=folder/'SmallVector.h'
    variant.write_text(change(original.read_text()))
    mapping={'type':'file','name':str(original),'external-contents':str(variant)}
    config=folder/'small.json'
    config.write_text(json.dumps({'version':0,'use-external-names':False,'roots':[mapping]}))
    return config


def emit(work,job,db,build,vfs):
    row,=[r for r in db if r['file'].endswith('/clang/lib/'+job['source'])]
    args=flags(row,job['arch'])
    dest=work/job['file']
    result=subprocess.run([build/'bin/clang-23','-resource-dir',build/'lib/clang/23',
                           '-ivfsoverlay',vfs,*args,'-o',dest],cwd=build,
                          timeout=600,capture_output=True)
    check(result.returncode==0 and not result.stderr, result.stderr[-800:])
    return work


def tally(rows,variant):
    # The declaration adds exactly one line in this version of the header.
    sender='SmallVector.h:583' if variant else 'SmallVector.h:582'
    counts=Counter()
    for row in rows:
        counts['regions']+=1
        counts['scheduling_units']+=row['n']
        if 'details' not in row: continue
        f=row['facts']
        counts['read_instructions']+=f['reads']
        counts['write_instructions']+=f['writes']
        counts['may_edges']+=f['may']
        for edge in row['details']['alias']:
            counts['query_'+edge['query']]+=1
            if refs(edge)==(sender,'SmallVector.h:83'):
                counts['copy_size_edge']+=1
                counts['copy_size_exposed']+=int(edge.get('if_independent',0)>0)
    return counts


def detail(file):
    with file.open('rb') as f:
        for line in f:
            check(line.startswith(b'PRIRODA '),'unexpected diagnostic')
            yield json.loads(line[8:])


def assembly(stock,job,root,flags,work):
    out=work/'units.s'
    cmd=cg(stock,job,root,out)
    cmd[cmd.index('-c')]='-S'
    subprocess.run([*cmd,*flags],check=True,timeout=600,capture_output=True)
    counts=Counter()
    # Only compiler-annotated stack operations, including folded accesses.
    with out.open() as f:
        for line in f:
            m=re.search(r'[;#]\s+(\d+)-byte (?:Folded )?(Spill|Reload)\b',line)
            if m: counts[m[2].lower()]+=1
    return dict(spill=counts['spill'],reload=counts['reload'])


def test(a,job,root,mode,folder):
    obj=folder/'result.o'
    stock=a.build/'bin/clang-23'
    extra=['-mllvm','-enable-aa-sched-mi=true'] if mode=='llvm_aa' else []
    measured=folder/'observe.log'
    with measured.open('wb') as err:
        c=subprocess.run([*cg(a.probe,job,root,obj),*extra],env=env('detail',job['arch']),
                         timeout=600,stderr=err)
    check(c.returncode==0,'failed instrumented '+mode)
    data=tally(detail(measured),mode=='size')
    observed=object_info(obj)
    subprocess.run([*cg(stock,job,root,obj),*extra],env=env('off',job['arch']),check=True,
                   timeout=600,capture_output=True)
    check(observed==object_info(obj),'observer changed code')
    data['disassembled']=observed['instructions']
    data.update(assembly(stock,job,root,extra,folder))
    return data


def run(a):
    a.build=a.build.resolve(strict=True)
    work=a.out.resolve()
    work.mkdir(parents=True,exist_ok=False)
    config=overlay(a.build,work)
    db=json.loads((a.build/'compile_commands.json').read_bytes())
    data=[]
    for job in sources(a.corpus):
        unit=job['source']
        if unit not in ('Sema/SemaLookup.cpp','Serialization/ASTWriter.cpp'): continue
        stem=job['file'][:-3]
        old=json.loads((a.capture/(stem+'.json')).read_bytes())
        check(old['input']==job,'changed baseline')
        base=tally(stream(a.capture,stem,'detail'),False)
        base['disassembled']=old['stock']['instructions']
        base.update(assembly(a.build/'bin/clang-23',job,a.corpus,[],work))
        row=dict(unit=unit,arch=job['arch'],stock=base)
        if job['arch']=='x86_64':
            row['llvm_aa']=test(a,job,a.corpus,'llvm_aa',work)
        updated=emit(work,job,db,a.build,config)
        row['size']=test(a,job,updated,'size',work)
        data.append(row)
        print(stem,[(k,row[k].get('copy_size_edge',0),row[k]['disassembled'])
                    for k in ('stock','llvm_aa','size') if k in row],flush=True)
        (work/'reload.json').write_text(json.dumps(data,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('build','probe','corpus','capture','out'):
        p.add_argument(key,type=Path)
    run(p.parse_args())
