"""python3 copies_run.py OUTDIR CLANG [modes]

Machine order against off, per function: allocator copies, static moves, and the weak edges and copy bias each order keeps."""
import json,os,re,shlex,subprocess,collections,sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
H=Path("/Volumes/Storage/priroda/fixcopies"); B=Path("/Volumes/Storage/priroda/boot"); S=Path("/Volumes/Storage/astra-build/stx-analysis-01a2968f/data/tier/stock")
O=H/sys.argv[1]; O.mkdir(exist_ok=True); CC=Path(sys.argv[2])
want=["Lex/Lexer.cpp","Lex/PPExpressions.cpp","Basic/Diagnostic.cpp","Parse/ParseExpr.cpp","CodeGen/CGExpr.cpp","Support/APInt.cpp","Analysis/ValueTracking.cpp","IR/Verifier.cpp","CodeGen/MachineScheduler.cpp","AST/Decl.cpp","Sema/SemaStmt.cpp","MC/MCAssembler.cpp"]
db=json.loads((S/"compile_commands.json").read_text()); rows={w:[x for x in db if x["file"].endswith("/lib/"+w)][0] for w in want}
clean={k:v for k,v in os.environ.items() if not k.startswith("STX_")}
modes={"off":{"STX_SHAPING":"demands"},"observe":{"STX_SHAPING":"demands","STX_READY":"observe"},
 "live":{"STX_SHAPING":"demands","STX_READY":"live"},"audit":{"STX_SHAPING":"demands","STX_READY":"audit"},
 "rest":{"STX_SHAPING":"demands","STX_READY":"audit","STX_STUDY":"llvm-unless-won"}}
pick=sys.argv[3].split(",") if len(sys.argv)>3 else list(modes)
import time
def quiet():
    # The other agent measures with judge.py in repeats; never compile while it does.
    while subprocess.run(["pgrep","-f","judge.py logs/"],capture_output=True).returncode==0: time.sleep(30)
def one(job):
    quiet()
    w,m=job; r=rows[w]; c=shlex.split(r["command"]); base=O/(w.replace("/","_")+"."+m); o=Path(str(base)+".o")
    c[c.index("-o")+1]=str(o); c[0]=str(CC); c[1:1]=["--driver-mode=g++","-resource-dir",str(S/"lib/clang/23")]
    st=O/("st-"+m+w.replace("/","_")); st.mkdir(exist_ok=True)
    e=dict(clean,STX_NESTED=str(B/"work/feedback/index.bin"),STX_SHAPE_STATS=str(st),**modes[m])
    with open(str(base)+".err","w") as f:
        subprocess.run(["nice",*c,"-fsave-optimization-record","-foptimization-record-file="+str(base)+".yaml","-foptimization-record-passes=regalloc"],cwd=r["directory"],env=e,stdout=f,stderr=f,check=True)
    return job
with ThreadPoolExecutor(4) as x: list(x.map(one,[(w,m) for w in want for m in pick]))
print("done")
