"""python3 copies_kinds.py TRACEDIR

Copies the allocator kept, by cause, against LLVM's own order (observe)."""
import collections,json,re,sys
from pathlib import Path
O=Path(sys.argv[1]); files=sorted({p.name.rsplit('.',2)[0] for p in O.glob('*.observe.json')})
VREG=re.compile(r'%\d+')
def regs(s): return set(VREG.findall(s.split('::')[0]))
def norm(s): return re.sub(r'\b(killed|dead|renamable) ','',s)
def kind(s):
    lhs,rhs=s.split(' = ',1)
    if '$' in lhs: return 'into physical'
    if '$' in rhs: return 'from physical'
    return 'virtual'
def broken(weak):
    out=collections.defaultdict(list); blk=None
    for l in weak:
        if l.startswith('WEAK'): blk=int(l.split()[2])
        else: out[blk].append(regs(l))
    return out
T={}; examples=collections.defaultdict(list); fnrows=collections.defaultdict(list)
for m in ('audit','rest'):
    t=collections.Counter()
    for f in files:
        base=json.loads((O/(f+'.observe.json')).read_text())
        p=O/(f+'.'+m+'.json')
        if not p.exists(): continue
        cur=json.loads(p.read_text())
        for fn,v in cur.items():
            b=base.get(fn)
            if b is None: t['functions missing']+=1; continue
            bk={(c[0],norm(c[1])):c for c in b['copies']}; br=broken(v['weak']); bb=broken(b['weak'])
            row=collections.Counter()
            for c in v['copies']:
                o=bk.get((c[0],norm(c[1])))
                if o is None: t['copy unmatched']+=1; continue
                if c[3]==o[3]: continue
                k=kind(c[1])
                if k=='virtual':
                    rs=regs(c[1])
                    if any(rs<=x for x in br.get(c[0],[])) and not any(rs<=x for x in bb.get(c[0],[])): k='virtual, weak edge broken'
                    elif any(rs<=x for x in bb.get(c[0],[])) and not any(rs<=x for x in br.get(c[0],[])): k='virtual, weak edge kept again'
                moved=' moved' if c[2]!=o[2] else ' same place'
                sign='+' if c[3] else '-'
                t[k+moved+' '+sign]+=1; row[k+' '+sign]+=1
                if len(examples[(m,k,sign)])<6: examples[(m,k,sign)].append((f,fn,c[0],c[1],o[2],c[2]))
            for k in ('split','reloads','spills'):
                t[k+' delta']+=v[k]-b[k]; row[k]+=v[k]-b[k]
            net=sum(c[3] for c in v['copies'])+v['split']-sum(c[3] for c in b['copies'])-b['split']
            t['net copies delta']+=net; row['net']+=net
            if row: fnrows[m].append((net,dict(row),f,fn))
    T[m]=t
for m,t in T.items():
    print('==',m,'against LLVM order')
    for k in sorted(t): print(f'  {k:50} {t[k]:+d}')
json.dump({m:dict(t) for m,t in T.items()},open(O/'causes.json','w'),indent=1)
print('\nexamples')
for (m,k,s),xs in sorted(examples.items()):
    if m!='audit': continue
    print(' ',m,k,s)
    for x in xs: print('    ',x[0],x[1][:70],'bb.%d'%x[2],x[3][:90],'pos',x[4],'->',x[5])
print('\nfunctions with largest net copy increase, audit')
for r in sorted(fnrows['audit'],key=lambda r:-r[0])[:15]: print('  ',r[0],r[1],r[2],r[3][:90])
