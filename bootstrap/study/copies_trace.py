"""Every function of one file in one mode: which copies the allocator kept.

python3 copies_trace.py OUTDIR FILE MODE
Streams the MIR printed after the machine scheduler and after the rewriter,
aligns each block's instructions between the two, and writes for each
function: the copies present before allocation, whether each survived, its
place in its block, the copies the allocator's splitting added, the spill
slot accesses, and the study's WEAK lines.
"""
import difflib,json,os,re,shlex,subprocess,sys
from pathlib import Path
H=Path('/Volumes/Storage/priroda/fixcopies'); B=Path('/Volumes/Storage/priroda/boot'); S=Path('/Volumes/Storage/astra-build/stx-analysis-01a2968f/data/tier/stock')
O=H/sys.argv[1]; O.mkdir(exist_ok=True); w=sys.argv[2]; mode=sys.argv[3]
modes={'off':{'STX_SHAPING':'demands'},'observe':{'STX_SHAPING':'demands','STX_READY':'observe'},
       'audit':{'STX_SHAPING':'demands','STX_READY':'audit'},
       'rest':{'STX_SHAPING':'demands','STX_READY':'audit','STX_STUDY':'llvm-unless-won'}}
db=json.loads((S/'compile_commands.json').read_text()); r=[x for x in db if x['file'].endswith('/lib/'+w)][0]
clean={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
OPC=re.compile(r'^[A-Z][A-Za-z0-9_]*$')
def opcode(s):
    rhs=s.split(' = ',1)[1] if ' = ' in s else s
    for t in rhs.replace(',',' ').split():
        if OPC.match(t): return t
    return ''
def blocks(lines):
    out={}; blk=None
    for line in lines:
        line=re.sub(r'^\d+B\t','',line).replace('\t','  ')
        s=line.strip()
        m=re.match(r'bb\.(\d+)',s)
        if m: blk=int(m[1]); out[blk]=[]; continue
        if blk is None or not s or not line.startswith('  '): continue
        if s.startswith(('successors:','liveins:',';','#','DBG_','CFI_INSTRUCTION','EH_LABEL')): continue
        out[blk].append(s)
    return out
def compare(fn,pre,post,weak):
    copies=[]; split=0; reloads=0; spills=0; per={}
    for b,ins in pre.items():
        a=[opcode(s) for s in ins]; after=post.get(b,[]); z=[opcode(s) for s in after]
        sm=difflib.SequenceMatcher(None,a,z,autojunk=False)
        match={}
        for i,j,n in sm.get_matching_blocks():
            for k in range(n): match[i+k]=j+k
        for i,s in enumerate(ins):
            if a[i]=='COPY': copies.append([b,s,i,i in match])
        per[b]=[sum(1 for x in z if x=='COPY'),sum(1 for j,s in enumerate(after) if '%stack' in s and z[j].startswith('LDR'))]
        hit=set(match.values())
        for j,s in enumerate(after):
            if j not in hit and z[j]=='COPY': split+=1
            if '%stack' in s and z[j].startswith('LDR'): reloads+=1
            if '%stack' in s and z[j].startswith('STR'): spills+=1
    return dict(copies=copies,split=split,reloads=reloads,spills=spills,weak=weak.get(fn,[]),per=per)
c=shlex.split(r['command']); c[c.index('-o')+1]='/dev/null'; c[0]=str(H/'shaper/clang-23')
c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
st=O/('st-'+mode); st.mkdir(exist_ok=True)
e=dict(clean,STX_NESTED=str(B/'work/feedback/index.bin'),STX_SHAPE_STATS=str(st),**modes[mode])
extra=['-mllvm','-print-after=machine-scheduler','-mllvm','-print-after=virtregrewriter']
p=subprocess.Popen(['nice',*c,*extra],cwd=r['directory'],env=e,stderr=subprocess.PIPE,stdout=subprocess.DEVNULL,text=True,errors='replace')
result={}; weak={}; cur=None; buf=None; which=None; pre={}; wfn=None
for line in p.stderr:
    line=line.rstrip('\n')
    if line.startswith('WEAK '):
        f=line.split(); wfn=f[1]; weak.setdefault(wfn,[]).append(line); continue
    if line.startswith('  BROKE') and wfn: weak[wfn].append(line); continue
    if line.startswith('# *** IR Dump After'):
        which='pre' if 'machine-scheduler' in line else 'post'; buf=[]; continue
    if buf is None: continue
    if line.startswith('# Machine code for function'):
        cur=line.split()[5].rstrip(':'); continue
    if line.startswith('# End machine code for function'):
        if which=='pre': pre[cur]=blocks(buf)
        elif cur in pre:
            result[cur]=compare(cur,pre.pop(cur),blocks(buf),weak)
            weak.pop(cur,None)
        buf=None; continue
    buf.append(line)
if p.wait(): raise SystemExit('compile failed')
(O/(w.replace('/','_')+'.'+mode+'.json')).write_text(json.dumps(result))
print(w,mode,len(result),'functions')
