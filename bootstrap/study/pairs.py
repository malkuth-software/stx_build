# Paired accesses (LDP, STP, LDNP, STNP, every width) and all instructions in
# the finished smoke objects: one shaped build against stock.
import os,re,subprocess,sys
from collections import Counter
from pathlib import Path
D=Path(os.environ['W'])/'smoke'
modes=sys.argv[1:] or ['stock0','new0']
def count(o):
    text=subprocess.run(['llvm-objdump','-d','--no-show-raw-insn',str(o)],capture_output=True,text=True,check=True).stdout
    c=Counter()
    for line in text.splitlines():
        m=re.match(r'\s+[0-9a-f]+:\s+(\S+)',line)
        if not m: continue
        op=m[1]; c['all']+=1
        if op in ('ldp','ldnp','ldpsw'): c['ldp']+=1
        elif op in ('stp','stnp'): c['stp']+=1
    return c
tot={m:Counter() for m in modes}
for o in sorted(D.glob('*.'+modes[0]+'.o')):
    name=o.name[:-len(modes[0])-3]; row=[]
    for m in modes:
        c=count(D/f'{name}.{m}.o'); tot[m]+=c; row.append(f"{c['ldp']:6} {c['stp']:6} {c['all']:7}")
    print(f'{name:34}',' | '.join(row))
a=tot[modes[0]]
for m in modes:
    t=tot[m]; print(f'{m:8} ldp {t["ldp"]} ({t["ldp"]-a["ldp"]:+}) stp {t["stp"]} ({t["stp"]-a["stp"]:+}) instructions {t["all"]} ({t["all"]-a["all"]:+})')
