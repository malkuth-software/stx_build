#!/usr/bin/env python3
"""Release a scheduled Priroda image only after a Lean kernel check.

The solver is an untrusted producer. The source is read independently.
The selected tape is read back from the actual serialized image. Only
natural numbers and closed constructor names enter generated Lean syntax.
Use a trusted toolchain, proof library and working directory.
"""
import argparse
from dataclasses import dataclass,replace
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parent
KINDS=('compute','mul','div','load','store','select','branch','marker',
       'call','fixed','opaque','cut','ordered','external')
BANKS='-ivu'
ALLOWED={'propext','Classical.choice','Quot.sound'}
MAX_BYTES=512<<20


def need(condition,message):
    if not condition: raise ValueError(message)


def natural(word):
    need(len(word)<=20 and re.fullmatch('[0-9]+',word),'expected a bounded unsigned integer')
    n=int(word)
    need(n<2**64,'integer overflow')
    return n


def bank(word):
    need(len(word)==1 and word in BANKS,'bank')
    return BANKS.index(word)


@dataclass(frozen=True)
class Row:
    kind:str
    result:int
    charge:int
    child:int|None
    args:tuple


@dataclass(frozen=True)
class Body:
    label:str
    contract:int
    independent:bool
    result:int
    parameters:tuple
    rows:tuple
    outputs:tuple


def parse(data):
    lines=[line.split() for line in data.decode('ascii').splitlines()
           if line.strip() and not line.lstrip().startswith('#')]
    need(lines and lines[0]==['stx.flow.1'],'missing flow header')
    bodies=[]
    header=None
    for line in lines[1:]:
        item=line[0]
        if header is None:
            need(len(line)==6 and item=='body','expected a body')
            _,label,c,effect,result,args=line
            need(re.fullmatch(r'[a-zA-Z0-9_.$-]{1,4096}',label),'invalid label')
            need(effect in ('ordered','independent'),'invalid contract')
            params=() if args=='-' else tuple(map(bank,args))
            header=(label,natural(c),effect=='independent',bank(result),params)
            rows=[]
        elif item=='end':
            need(len(line)<=2,'too many exports')
            bodies.append(Body(*header,tuple(rows),tuple(map(natural,line[1:]))))
            header=None
        else:
            need(len(line)>=3 and item in KINDS,'unknown operation')
            code,result,charge,*words=line
            child=None
            if words and words[0].startswith('@'):
                child=natural(words.pop(0)[1:])
                need(child<len(bodies),'callee is not already defined')
            args=tuple(None if s=='_' else natural(s) for s in words)
            need(all(n is None or n<len(header[-1])+len(rows) for n in args),'noncausal input')
            rows.append(Row(code,bank(result),natural(charge),child,args))
    need(bodies and header is None,'empty or incomplete flow')
    return tuple(bodies)


def flow(bodies):
    lines=['stx.flow.1']
    for b in bodies:
        effect='independent' if b.independent else 'ordered'
        params=''.join(BANKS[i] for i in b.parameters) or '-'
        lines.append(f'body {b.label} {b.contract} {effect} {BANKS[b.result]} {params}')
        for row in b.rows:
            parts=[row.kind,BANKS[row.result],str(row.charge)]
            if row.child is not None: parts.append('@'+str(row.child))
            parts.extend('_' if n is None else str(n) for n in row.args)
            lines.append(' '.join(parts))
        lines.append(' '.join(['end',*map(str,b.outputs)]))
    return ('\n'.join(lines)+'\n').encode('ascii')


def permutation(seq,n):
    need(type(seq) is list and len(seq)==n and all(type(x) is int for x in seq)
         and sorted(seq)==list(range(n)),'invalid site permutation')
    return seq


def inverse(ns):
    result=[0]*len(ns)
    for i,v in enumerate(ns): result[v]=i
    return result


def names(body,seq):
    p=len(body.parameters)
    back=list(range(p))+[p+i for i in permutation(seq,len(body.rows))]
    return back,inverse(back)


def materialize(body,seq):
    _,mapping=names(body,seq)
    rows=[]
    for i in seq:
        op=body.rows[i]
        args=tuple(None if a is None else mapping[a] for a in op.args)
        rows.append(replace(op,args=args))
    return replace(body,rows=tuple(rows),outputs=tuple(mapping[x] for x in body.outputs))


def array(items):
    return '['+','.join(map(str,items))+']'


def optional(n):
    return 'none' if n is None else 'some '+str(n)


def lean_body(b,seq):
    records=[]
    for j,(i,op) in enumerate(zip(permutation(seq,len(b.rows)),b.rows,strict=True)):
        token=f'⟨{i}, .{op.kind}, {op.result}, {op.charge}, {optional(op.child)}⟩'
        args=array(optional(a) for a in op.args)
        records.append(f'⟨{token}, {len(b.parameters)+j}, {args}⟩')
    items=',\n    '.join(records)
    dep='true' if b.independent else 'false'
    return (f'⟨{b.contract}, {dep}, {b.result}, {array(b.parameters)},\n'
            f'   [{items}], {array(b.outputs)}⟩')


def certificate(source,selected,orders):
    need(len(source)==len(selected)==len(orders),'wrong number of bodies')
    before=[]
    after=[]
    layouts=[]
    for old,new,seq in zip(source,selected,orders,strict=True):
        need(old.label==new.label,'body identity changed')
        back,forward=names(old,seq)
        before.append(lean_body(old,list(range(len(old.rows)))))
        after.append(lean_body(new,seq))
        layouts.append('⟨'+array(back)+', '+array(forward)+'⟩')
    return f'''import Priroda.Program
set_option autoImplicit false
set_option maxRecDepth 65536
set_option maxHeartbeats 5000000
namespace Priroda.Instance

def source : List Body := {array(before)}
def selected : List Body := {array(after)}
def layouts : List Layout := {array(layouts)}

-- This proves acceptance of the actual candidate, not just the fallback.
theorem accepted : check source selected layouts = true := by decide +kernel

theorem equivalent {{V W : Type}} (p : Primitives V W) (body : Nat) (xs : List V) (w : W) :
    compile p selected body xs w = compile p source body xs w := by
  rw [checked_program p source selected layouts accepted]

#print axioms Priroda.Instance.equivalent
end Priroda.Instance
'''


def invoke(args,folder=ROOT,stdin=None):
    p=subprocess.run(args,input=stdin,capture_output=True,cwd=folder,timeout=240)
    if p.returncode:
        why=(p.stderr+p.stdout).decode('utf8','replace')[:1700]
        raise ValueError(f'{Path(args[0]).name} failed ({p.returncode})\n'+why)
    return p.stdout


def check_kernel(path):
    log=invoke(['lake','env','lean','-DwarningAsError=true',str(path.resolve())]).decode('utf8')
    matches=re.findall(r"'Priroda\.Instance\.equivalent' depends on axioms:\s*\[([^\]]*)\]",log)
    need(len(matches)==1,'no unique theorem audit')
    axioms={s.strip() for s in matches[0].split(',')}
    need(axioms<=ALLOWED,'unapproved proof dependencies')
    return log


def digest(path):
    with path.open('rb') as f: return hashlib.file_digest(f,'sha256').hexdigest()


def binary(a,name):
    if a.bin: return str(a.bin.resolve()/name)
    path=shutil.which(name)
    need(path,'missing '+name)
    return path


def checked_blob(path):
    with path.open('rb') as stream:
        need(os.fstat(stream.fileno()).st_size<=MAX_BYTES,'input too large')
        data=stream.read(MAX_BYTES+1)
    need(len(data)<=MAX_BYTES,'input grew')
    return data


def propose(a,d):
    original=d/'source.flow'
    output=d/'selected.dna'
    original.write_bytes(checked_blob(a.input))
    source=parse(original.read_bytes())
    engine=binary(a,'stx-priroda')
    baseline=d/'input.dna'
    invoke([engine,'encode',a.arch,original,baseline])
    need(parse(invoke([engine,'flow',baseline]))==source,'source reader disagreement')
    if a.dispatch:
        need(len(source)==1 and not a.frames and not a.guide,'use one unbound leaf')
        raw=invoke([binary(a,'stx-dispatch'),a.arch,original,a.dispatch])
        proposal=json.loads(raw)
        need(proposal['status']=='priced','dispatch produced no order')
        orders=[proposal['candidate_order']]
        target=materialize(source[0],orders[0])
        rendered=d/'candidate.flow'
        rendered.write_bytes(flow([target]))
        invoke([engine,'encode',a.arch,rendered,output])
    else:
        command=[binary(a,'stx-hierarchy'),a.arch,original,'--save',output]
        if a.frames: command.append('--frames')
        guide=None
        if a.guide:
            command.append('--guide')
            guide=checked_blob(a.guide)
        raw=invoke(command,stdin=guide)
        reports=list(map(json.loads,raw.splitlines()))
        need(len(reports)==len(source),'missing output body')
        orders=[]
        for i,report in enumerate(reports):
            need(report['body']==i,'bad identity')
            order=report['order']
            if order==[]: order=list(range(len(source[i].rows)))
            orders.append(order)
    need(output.is_file(),'missing image')
    exported=invoke([engine,'flow',output])
    target=parse(exported)
    theorem=certificate(source,target,orders)
    (d/'selected.flow').write_bytes(exported)
    (d/'orders.json').write_text(json.dumps(orders,separators=(',',':'))+'\n')
    (d/'solver.jsonl').write_bytes(raw)
    (d/'Proof.lean').write_text(theorem,encoding='utf8')
    audit=check_kernel(d/'Proof.lean')
    (d/'axioms.txt').write_text(audit)
    return dict(architecture=a.arch,route=a.dispatch or 'hierarchy',bodies=len(source),
                changed=sum(v!=list(range(len(v))) for v in orders),
                theorem='Priroda.Instance.equivalent',source_language_permission=False)


FILES=('source.flow','orders.json','selected.flow','selected.dna','solver.jsonl','Proof.lean','axioms.txt')


def produce(a):
    target=a.output.absolute()
    need(not target.exists(),'use a fresh output directory')
    target.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        work=Path(tmp)
        record=propose(a,work)
        record['files']={name:digest(work/name) for name in FILES}
        # Do not expose a scheduled image on a failed proof. Manifest is
        # written last. Consumers reject a missing or incomplete manifest.
        target.mkdir(mode=0o700)
        for name in FILES: (work/name).rename(target/name)
        with (target/'manifest.json').open('x') as f:
            f.write(json.dumps(record,indent=2)+'\n')
        print(json.dumps({k:v for k,v in record.items() if k!='files'}))


def audit(a):
    d=a.output.resolve()
    record=json.loads(checked_blob(d/'manifest.json'))
    need({f:digest(d/f) for f in FILES}==record['files'],'changed certificate bundle')
    if a.input: need(digest(a.input)==digest(d/'source.flow'),'different original input')
    src=parse(checked_blob(d/'source.flow'))
    dst=parse(checked_blob(d/'selected.flow'))
    recovered=invoke([binary(a,'stx-priroda'),'flow',d/'selected.dna'])
    need(parse(recovered)==dst,'stored program mismatch')
    text=certificate(src,dst,json.loads(checked_blob(d/'orders.json')))
    # Never ask Lean to elaborate proof scripts supplied by a stranger.
    with tempfile.TemporaryDirectory() as tmp:
        script=Path(tmp)/'Proof.lean'
        script.write_text(text,encoding='utf8')
        need(script.read_bytes()==checked_blob(d/'Proof.lean'),'different theorem')
        print(check_kernel(script).strip())


def main():
    p=argparse.ArgumentParser(description=__doc__)
    subs=p.add_subparsers(required=True)
    make=subs.add_parser('schedule')
    make.add_argument('arch',choices=['arm64','x86_64'])
    make.add_argument('input',type=Path)
    make.add_argument('output',type=Path)
    make.add_argument('--dispatch',choices=['longest','conserve','slack'],
                      help='check the raw single-body candidate even if it costs more')
    make.add_argument('--frames',action='store_true')
    make.add_argument('--guide',type=Path)
    make.set_defaults(action=produce)
    again=subs.add_parser('audit')
    again.add_argument('output',type=Path)
    again.add_argument('--input',type=Path,help='compare to this original')
    again.set_defaults(action=audit)
    for parser in (make,again):
        parser.add_argument('--bin',type=Path,help='directory with the three Priroda commands')
    a=p.parse_args()
    try: a.action(a)
    except (ValueError,KeyError,OSError,IndexError,TypeError,subprocess.SubprocessError) as error:
        p.error(str(error))


if __name__=='__main__': main()
