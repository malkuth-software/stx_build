"""Run each version of the workload on both kinds of core and compare.

A run counts only if its output and exit code match the same binary under
qemu, and all versions agree with each other. Everything else is reported as
invalid and leaves no number.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import os
import re
import subprocess
import sys

HERE=Path(__file__).resolve().parent
# The sections between marks of stages.cpp. None is work between stages.
STAGES=('lexer','parse','emit',None,'optimize',None,'generate')
WANTED={
    'instructions':r'system\.(?:measured|cpu)\.commitStats0\.numInstsNotNOP',
    'cycles':r'system\.(?:measured|cpu)\.numCycles',
    'idle':r'system\.(?:measured|cpu)\.idleCycles',
    'data misses':r'system\.dcache\.overallMisses::total',
    'code misses':r'system\.icache\.overallMisses::total',
    'mispredicted':r'system\.(?:measured|cpu)\.branchPred\.mispredicted_0::total',
    'discarded':r'system\.(?:measured|cpu)\.executeStats0\.numDiscardedOps',
    'L2 misses':r'system\.l2\.overallMisses::total',
    # What gem5 says about waiting. Minor reports only idle cycles and the
    # above; O3 reports the state of each stage, cycle by cycle.
    'fetch waits for code':r'system\.(?:measured|cpu)\.fetchStats0\.icacheStallCycles',
    'decode blocked':r'system\.(?:measured|cpu)\.decode\.status::Blocked',
    'rename blocked':r'system\.(?:measured|cpu)\.rename\.status::Blocked',
    'rename serializes':r'system\.(?:measured|cpu)\.rename\.status::SerializeStall',
    'issue queue full':r'system\.(?:measured|cpu)\.rename\.IQFullEvents',
    'load queue full':r'system\.(?:measured|cpu)\.rename\.LQFullEvents',
    'store queue full':r'system\.(?:measured|cpu)\.rename\.SQFullEvents',
    'squashed instructions':r'system\.(?:measured|cpu)\.commit\.commitSquashedInsts',
}


def sections(text):
    found=[]
    for part in text.split('---------- Begin Simulation Statistics ----------')[1:]:
        row={}
        for name,key in WANTED.items():
            # Both cores appear after a switch. The idle one reads zero.
            values=[float(v) for v in re.findall(r'^'+key+r'\s+(\S+)',part,re.M) if v not in ('nan','inf')]
            row[name]=int(max(values,default=0))
        found.append(row)
    return found


def run(a,version,core,reference):
    out=a.out/f'{version}-{core}'
    out.mkdir(parents=True,exist_ok=True)
    program=a.versions/version/'program'
    slot=[sys.executable,'-B',HERE/'slot.py'] if 'SLOT_DIR' in os.environ else []
    p=subprocess.run([*slot,'nice','-n','15',a.gem5,'-r','-e','-d',out,HERE/'machine.py',core,program,'simulated',a.input,str(a.rounds)],
                     capture_output=True,text=True)
    log=(out/'simout.txt').read_text() if (out/'simout.txt').exists() else ''
    code=re.search(r'stopped: .* code (\d+) marks (\d+)',log)
    text=(out/'program.txt').read_text() if (out/'program.txt').exists() else ''
    if p.returncode or not code or int(code[1])!=reference[0] or text!=reference[1]: return None
    found=sections((out/'stats.txt').read_text())
    if int(code[2])!=len(STAGES)+1 or len(found)<len(STAGES): return None
    return found[:len(STAGES)]


def main(a):
    a.gem5,a.versions,a.input=a.gem5.resolve(),a.versions.resolve(),a.input.resolve()
    a.out=a.out.resolve()
    names=a.names.split(',')
    truth={}
    for v in names:
        p=subprocess.run([*a.qemu.split(),a.versions/v/'program','plain',a.input,str(a.rounds)],capture_output=True,text=True)
        truth[v]=(p.returncode,p.stdout)
    if len(set(truth.values()))!=1 or truth[names[0]][0]: raise SystemExit(f'versions disagree outside the simulator: {truth}')
    print(truth[names[0]][1],end='')
    jobs=[(v,c) for v in names for c in a.cores.split(',')]
    with ThreadPoolExecutor(a.jobs) as pool:
        done=dict(zip(jobs,pool.map(lambda job: run(a,*job,truth[job[0]]),jobs)))
    table={}
    for (version,core),found in done.items():
        if found is None:
            print(version,core,'INVALID')
            continue
        rows={s:r for s,r in zip(STAGES,found) if s}
        rows['whole']={k:sum(r[k] for r in found) for k in WANTED}
        table[version+' '+core]=rows
    a.out.mkdir(parents=True,exist_ok=True)
    (a.out/'table.json').write_text(json.dumps(table,indent=1)+'\n')
    for core in a.cores.split(','):
        base=table.get(names[0]+' '+core)
        for version in names:
            rows=table.get(version+' '+core)
            if not rows or not base: continue
            print(core,version)
            for stage in (*[s for s in STAGES if s],'whole'):
                row=rows[stage]
                cells=[f'{k} {v} ({100*(v/base[stage][k]-1):+.2f}%)' if base[stage][k] else f'{k} {v}' for k,v in row.items()]
                print('  ',stage.ljust(9),'; '.join(cells))


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('gem5',type=Path)
    p.add_argument('versions',type=Path)
    p.add_argument('input',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--names',default='stock,all,machine,windows,branches')
    p.add_argument('--cores',default='inorder,ooo2,ooo8')
    p.add_argument('--rounds',type=int,default=20)
    p.add_argument('--qemu',default='qemu-aarch64')
    p.add_argument('--jobs',type=int,default=2)
    main(p.parse_args())
