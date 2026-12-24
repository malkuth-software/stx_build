"""groups.py BASEKIT DKIT OUT : swap lists for hybrids of two link kits (kit.py).

Every archive and object clang-23's link names is put in one group by library; OUT/<group>.swaps
replaces the group's inputs of BASEKIT by DKIT's, for relinkkit.sh. Both kits must name the same
inputs in the same order. Groups used on 2026-12-23: front = sema + ast + lexbasic + clangcg,
middle = mid, backsup = back + support."""
import os,shlex,sys
B,D,O=sys.argv[1:4]

def inputs(kit):
    w=shlex.split(open(os.path.join(kit,'link.cmd')).read())
    return [x for x in w if (x.endswith('.a') or x.endswith('.o')) and not x.startswith('/')]

def group(x):
    n=os.path.basename(x)
    if x.endswith('.o'): return 'lexbasic'
    if n in ('libclangSema.a','libclangParse.a'): return 'sema'
    if n.startswith('libclangAST') or n in ('libclangAnalysis.a','libclangEdit.a'): return 'ast'
    if n=='libclangCodeGen.a': return 'clangcg'
    if n.startswith('libclang') or n.startswith('liblld'): return 'lexbasic'
    back=('CodeGen','SelectionDAG','GlobalISel','AsmPrinter','MC','AArch64','X86','Target','CodeGenTypes','CFIInstr')
    if any(n.startswith('libLLVM'+b) for b in back): return 'back'
    mid=('Analysis','ipo','Vectorize','ScalarOpts','TransformUtils','InstCombine','AggressiveInstCombine','Passes',
         'Instrumentation','ObjCARC','Coroutines','CFGuard','HipStdPar','Linker','IRPrinter','SandboxIR','Core',
         'IRReader','BitReader','BitWriter','LTO')
    if any(n.startswith('libLLVM'+b) for b in mid): return 'mid'
    return 'support'

ins=inputs(B)
if ins!=inputs(D): raise SystemExit('the kits name different link inputs')
groups={}
for x in ins: groups.setdefault(group(x),[]).append(x)
os.makedirs(O,exist_ok=True)
for k,v in groups.items():
    same=sum(open(os.path.join(B,x),'rb').read()==open(os.path.join(D,x),'rb').read() for x in v)
    print(k,len(v),'inputs,',same,'byte-identical between kits')
    with open(os.path.join(O,k+'.swaps'),'w') as f:
        for x in v: f.write('%s %s\n'%(x,os.path.join(D,x)))
merged={'front':('sema','ast','lexbasic','clangcg'),'middle':('mid',),'backsup':('back','support')}
for m,parts in merged.items():
    with open(os.path.join(O,m+'.swaps'),'w') as f:
        for p in parts: f.write(open(os.path.join(O,p+'.swaps')).read())
