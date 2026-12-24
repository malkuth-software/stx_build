"""record.py ROOT LAB CLANG PERIOD WINDOW CAPACITY : compile the twelve judge files once each with
the instrumented CLANG, one after another, with calls.cpp recording into ROOT/traces/<n>.<pid>.*.
Outputs go to ROOT/tmp and are compared with stock's outputs by SHA-256 (recorded, not required:
the instrumented compiler's code differs, its output must not)."""
import hashlib,json,os,shlex,subprocess,sys,time
from pathlib import Path
R=Path(sys.argv[1]); L=Path(sys.argv[2]); C=sys.argv[3]; period,window,capacity=sys.argv[4:7]
S=L/'data/tier/stock'
want='Lex/Lexer.cpp Lex/PPExpressions.cpp Basic/Diagnostic.cpp Parse/ParseExpr.cpp CodeGen/CGExpr.cpp Support/APInt.cpp Analysis/ValueTracking.cpp IR/Verifier.cpp CodeGen/MachineScheduler.cpp AST/Decl.cpp Sema/SemaStmt.cpp MC/MCAssembler.cpp'.split()
db=json.loads((S/'compile_commands.json').read_text()); rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in want}
clean={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CMAKE_','LAYOUT_'))}
out=[]
for k,w in enumerate(want):
    o=R/f'tmp/rec-{k}.o'; o.unlink(missing_ok=True)
    c=shlex.split(rows[w]['command']); c[c.index('-o')+1]=str(o); c[0]=C; c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
    env=dict(clean,LAYOUT_OUT=str(R/f'traces/{k}'),LAYOUT_PERIOD=period,LAYOUT_WINDOW=window,LAYOUT_CAPACITY=capacity)
    t=time.time(); subprocess.run(c,cwd=rows[w]['directory'],env=env,check=True,capture_output=True)
    out.append(dict(file=w,index=k,seconds=round(time.time()-t,1),sha=hashlib.sha256(o.read_bytes()).hexdigest()[:16]))
    o.unlink(); print(json.dumps(out[-1]),flush=True)
