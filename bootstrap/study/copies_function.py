"""For one function: which copies survive allocation in each mode, and why.

python3 copies_function.py OUTDIR FILE FUNCTION [modes]
Dumps MIR after the machine scheduler and after the rewriter, aligns each
block's instructions between the two dumps, and lists the copies present
before allocation that are still there after it.
"""
import difflib,json,os,re,shlex,subprocess,sys
from pathlib import Path
H=Path('/Volumes/Storage/priroda/fixcopies'); B=Path('/Volumes/Storage/priroda/boot'); S=Path('/Volumes/Storage/astra-build/stx-analysis-01a2968f/data/tier/stock')
O=H/sys.argv[1]; O.mkdir(exist_ok=True); w=sys.argv[2]; fn=sys.argv[3]
modes={'off':{'STX_SHAPING':'demands'},'observe':{'STX_SHAPING':'demands','STX_READY':'observe'},'audit':{'STX_SHAPING':'demands','STX_READY':'audit'},
       'rest':{'STX_SHAPING':'demands','STX_READY':'audit','STX_STUDY':'llvm-unless-won'}}
pick=sys.argv[4].split(',') if len(sys.argv)>4 else ['off','audit']
db=json.loads((S/'compile_commands.json').read_text()); r=[x for x in db if x['file'].endswith('/lib/'+w)][0]
clean={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
FLAGS={'dead','killed','renamable','undef','implicit','implicit-def','internal','early-clobber','debug-use','nsw','nuw','exact','frame-setup','frame-destroy','nofpexcept','disjoint','nneg','samesign'}
def opcode(line):
    rhs=line.split(' = ',1)[1] if ' = ' in line else line
    for t in rhs.replace(',',' ').split():
        if t in FLAGS: continue
        return t
    return ''
def dumps(text):
    out=[]; cur=None
    for line in text.splitlines():
        line=re.sub(r'^\d+B\t','',line).replace('\t','  ')
        if line.startswith('# *** IR Dump After'):
            cur={'pass':line,'blocks':{}}; out.append(cur); blk=None; continue
        if cur is None: continue
        s=line.strip()
        m=re.match(r'bb\.(\d+)',s)
        if m: blk=int(m[1]); cur['blocks'][blk]=[]; continue
        if blk is None or not s or s.startswith(('successors:','liveins:',';','#')) or not line.startswith('  '): continue
        if s.startswith(('DBG_','CFI_INSTRUCTION','EH_LABEL','BROKE','WEAK','READY')): continue
        cur['blocks'][blk].append(s)
    return out
def copy_regs(s):
    m=re.match(r'(?:\w[\w-]* )*([$%][\w.]+)(?::[\w]+)? = COPY (?:\w[\w-]* )*([$%][\w.]+)',s)
    return (m[1],m[2]) if m else None
def run(m):
    c=shlex.split(r['command']); c[c.index('-o')+1]='/dev/null'; c[0]=str(H/'shaper/clang-23')
    c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
    st=O/('st-'+m); st.mkdir(exist_ok=True)
    e=dict(clean,STX_NESTED=str(B/'work/feedback/index.bin'),STX_SHAPE_STATS=str(st),**modes[m])
    extra=['-mllvm','-print-after=machine-scheduler','-mllvm','-print-after=virtregrewriter','-mllvm','-filter-print-funcs='+fn]
    p=subprocess.run(['nice',*c,*extra],cwd=r['directory'],env=e,capture_output=True,text=True)
    if p.returncode: k=p.stderr.find('Stack dump'); print(p.stderr[max(0,k-1500):k+1500]); raise SystemExit(1)
    (O/(fn[:60]+'.'+m+'.err')).write_text(p.stderr)
    d=dumps(p.stderr); pre,post=d[0]['blocks'],d[1]['blocks']
    survived={}; inserted=[]
    for b in pre:
        a=[opcode(s) for s in pre[b]]; z=[opcode(s) for s in post.get(b,[])]
        sm=difflib.SequenceMatcher(None,a,z,autojunk=False)
        match={}
        for i,j,n in sm.get_matching_blocks():
            for k in range(n): match[i+k]=j+k
        for i,s in enumerate(pre[b]):
            if a[i]!='COPY': continue
            survived[(b,s)]=(i,post[b][match[i]] if i in match else None)
        mj=set(match.values())
        for j,s in enumerate(post.get(b,[])):
            if j not in mj and opcode(s)=='COPY': inserted.append((b,s))
    weak={}; keep=False
    for l in p.stderr.splitlines():
        if l.startswith('WEAK'):
            f=l.split(); keep=f[1]==fn
            if keep: weak.setdefault(int(f[2]),[]).append(l)
        elif l.startswith('  BROKE') and keep: weak[int(f[2])].append(l)
    return dict(pre=pre,survived=survived,inserted=inserted,weak=weak)
R={m:run(m) for m in pick}
base=R[pick[0]]
for m in pick[1:]:
    cur=R[m]
    print(f'== {fn} {m} against {pick[0]}')
    print('  copies before allocation',len(cur['survived']),' kept by allocator',pick[0],sum(1 for v in base['survived'].values() if v[1]),m,sum(1 for v in cur['survived'].values() if v[1]),
          ' split copies inserted',pick[0],len(base['inserted']),m,len(cur['inserted']))
    for key,(i,after) in sorted(cur['survived'].items()):
        was=base['survived'].get(key,(None,None))
        if bool(after)==bool(was[1]): continue
        b,s=key
        print(f'  bb.{b} {"KEPT now" if after else "removed now"}: {s}\n      {pick[0]} pos {was[0]} -> {was[1]}\n      {m} pos {i} -> {after}')
        for l in cur['weak'].get(b,[]): print('      ',m,l[:300])
        for l in base['weak'].get(b,[]): print('      ',pick[0],l[:300])
    shown=set()
    for key,(i,after) in sorted(cur['survived'].items()):
        was=base['survived'].get(key,(None,None))
        if bool(after)==bool(was[1]) or key[0] in shown or len(shown)>=int(os.environ.get('SHOW','3')): continue
        b=key[0]; shown.add(b)
        print(f'  --- bb.{b} before allocation: {pick[0]} | {m}')
        L,Rr=base['pre'][b],cur['pre'][b]
        for k in range(max(len(L),len(Rr))):
            l=L[k] if k<len(L) else ''; q=Rr[k] if k<len(Rr) else ''
            print(f'    {k:3} {l[:95]:95} | {q[:95]}')
    for b,s in cur['inserted']: print(f'  inserted {m} bb.{b}: {s}')
    for b,s in base['inserted']: print(f'  inserted {pick[0]} bb.{b}: {s}')
