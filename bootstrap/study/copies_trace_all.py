"""Run copies_trace.py over the 12 files in three modes, four at a time, pausing while the other agent measures."""
import subprocess,sys,time
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
files=['Lex/Lexer.cpp','Lex/PPExpressions.cpp','Basic/Diagnostic.cpp','Parse/ParseExpr.cpp','CodeGen/CGExpr.cpp','Support/APInt.cpp','Analysis/ValueTracking.cpp','IR/Verifier.cpp','CodeGen/MachineScheduler.cpp','AST/Decl.cpp','Sema/SemaStmt.cpp','MC/MCAssembler.cpp']
modes=sys.argv[2].split(',') if len(sys.argv)>2 else ['observe','audit','rest']
def one(job):
    while subprocess.run(['pgrep','-f','judge.py logs/'],capture_output=True).returncode==0: time.sleep(30)
    p=subprocess.run(['python3','-B',str(Path(__file__).parent/'copies_trace.py'),sys.argv[1],*job],capture_output=True,text=True)
    print(p.stdout.strip(),p.stderr[-500:],flush=True)
with ThreadPoolExecutor(4) as x: list(x.map(one,[(f,m) for f in files for m in modes]))
print('finished')
