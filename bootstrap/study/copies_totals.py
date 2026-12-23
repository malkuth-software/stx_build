"""Read a run of copies_run.py: totals by mode, byte checks, per-function copies against weak edges kept."""
import collections,hashlib,json,re,subprocess,sys
from pathlib import Path
O=Path(sys.argv[1])
modes=[m for m in ('off','observe','live','audit','rest') if list(O.glob('*.'+m+'.o'))]
files=sorted({p.name.rsplit('.',2)[0] for p in O.glob('*.o')})

def digest(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def kinds(o):
    d=subprocess.run(['llvm-objdump','-d','--no-show-raw-insn','--no-leading-addr',str(o)],capture_output=True,text=True).stdout
    ops=collections.Counter(); per=collections.defaultdict(collections.Counter); fn=None
    for line in d.splitlines():
        if line.endswith('>:'): fn=line[line.index('<')+1:-2]; continue
        t=line.split()
        if not t or t[0].endswith(':') or line.startswith('Disassembly'): continue
        mn=t[0]
        if mn=='mov' and len(t)>2 and t[2].rstrip(',').startswith(('x','w')) and t[1][0] in 'xw': mn='mov reg'
        if mn in('str','stur','ldr','ldur','stp','ldp') and 'sp' in line.split('[')[-1][:4]: mn+=' [sp]'
        ops[mn]+=1; per[fn][mn]+=1; per[fn]['all']+=1
    return ops,per
def remarks(y):
    tot=collections.Counter(); per=collections.defaultdict(collections.Counter); name=None; fn=None
    for line in y.read_text().splitlines():
        if line.startswith('---'): name=None; fn=None
        elif line.startswith('Name:'): name=line.split()[1]
        elif line.startswith('Function:'): fn=line.split(None,1)[1].strip().strip("'")
        elif name=='SpillReloadCopies':
            m=re.match(r"\s*- (Num\w+):\s*'?(\d+)",line)
            if m: tot[m[1]]+=int(m[2]); per[fn][m[1]]+=int(m[2])
    return tot,per
def weak(e):
    per=collections.defaultdict(collections.Counter); tot=collections.Counter(); broke=collections.defaultdict(list); last=None
    for line in e.read_text(errors='replace').splitlines():
        if line.startswith('WEAK '):
            t=line.split(); fn=t[1]; v=[int(x) for x in t[3:]]
            n,verdict,follows,w,bin_,bfin,lin,lfin,ein,efin=v
            key='won' if verdict==0 else 'kept'
            c=per[fn]
            for k,x in (('weak',w),('broken_incoming',bin_),('broken_final',bfin),('late_incoming',lin),('late_final',lfin),('early_incoming',ein),('early_final',efin)):
                c[k]+=x; tot[k]+=x; tot[key+' '+k]+=x
            tot['regions']+=1; tot[key+' regions']+=1; last=(fn,t[2])
        elif line.startswith('  BROKE') and last: broke[last[0]].append((last[1],line[8:]))
    return tot,per,broke

R={}
for m in modes:
    T=collections.Counter(); A=collections.Counter(); W=collections.Counter(); PF=collections.defaultdict(collections.Counter); BR={}
    for f in files:
        ops,per=kinds(O/(f+'.'+m+'.o')); T.update(ops)
        a,pa=remarks(O/(f+'.'+m+'.yaml')); A.update(a)
        for fn,c in per.items(): PF[f+' '+fn[1:]].update({'mov':c['mov reg'],'all':c['all']})
        for fn,c in pa.items(): PF[f+' '+fn].update({'copies':c['NumVRCopies'],'spills':c['NumSpills'],'reloads':c['NumReloads']})
        if m in ('observe','audit','rest'):
            w,pw,br=weak(O/(f+'.'+m+'.err')); W.update(w)
            for fn,c in pw.items(): PF[f+' '+fn].update(c)
            for fn,b in br.items(): BR[f+' '+fn]=b
    R[m]=dict(T=T,A=A,W=W,PF=PF,BR=BR)

print('byte checks')
for f in files:
    d={m:digest(O/(f+'.'+m+'.o')) for m in modes}
    print(f'  {f:40} observe==off {d.get("observe")==d.get("off")}  audit==live {d.get("audit")==d.get("live")}  rest==off {d.get("rest")==d.get("off")}')
print('\nstatic instructions and allocator remarks')
print(f'  {"":12}'+''.join(f'{m:>10}' for m in modes))
for k in ['all','mov reg','nop']:
    print(f'  {k:12}'+''.join(f'{(sum(R[m]["T"].values()) if k=="all" else R[m]["T"][k]):>10}' for m in modes))
for k in ['NumVRCopies','NumSpills','NumReloads','NumFoldedSpills','NumFoldedReloads']:
    print(f'  {k:12}'+''.join(f'{R[m]["A"][k]:>10}' for m in modes))
base=R['off']['T']
for m in modes[1:]:
    b=R[m]['T']
    print(f'\n  top changes {m} - off:',', '.join(f'{k} {b[k]-base[k]:+d}' for k in sorted(set(b)|set(base),key=lambda k:-abs(b[k]-base[k]))[:10]))
print('\nweak edges and copy bias (regions logged)')
for m in ('observe','audit','rest'):
    if m in R: print(' ',m,dict(R[m]['W']))
json.dump({m:{'T':R[m]['T'],'A':R[m]['A'],'W':R[m]['W']} for m in modes},open(O/'totals.json','w'),indent=1)
# Per function, the change in copies against the change in weak edges broken.
rows=[]
o,a=R['off']['PF'],R['audit']['PF']; ob=R['observe']['PF']
for fn in set(o)|set(a):
    rows.append((a[fn]['copies']-o[fn]['copies'],a[fn]['mov']-o[fn]['mov'],a[fn]['broken_final']-ob[fn]['broken_final'],
                 a[fn]['late_final']-ob[fn]['late_final'],a[fn]['early_final']-ob[fn]['early_final'],a[fn]['all']-o[fn]['all'],fn))
rows.sort(key=lambda r:(-r[0],r[6]))
json.dump(rows,open(O/'functions.json','w'))
print('\nfunctions with most extra allocator copies, audit - off: copies, mov reg, weak broken (vs LLVM order), from-phys late, to-phys early, all, name')
for r in rows[:25]: print('  ',*r[:6],r[6][:110])
def bucket(rows,i):
    g=collections.defaultdict(lambda:[0,0,0])
    for r in rows:
        k='<0' if r[i]<0 else ('0' if r[i]==0 else '>0'); g[k][0]+=1; g[k][1]+=r[0]; g[k][2]+=r[1]
    return dict(g)
print('\nby change in weak edges broken: [functions, extra copies, extra mov reg]',bucket(rows,2))
print('by change in from-phys lateness:',bucket(rows,3))
print('by change in to-phys earliness:',bucket(rows,4))
