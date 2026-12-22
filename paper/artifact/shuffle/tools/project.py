"""Validate the scheduler permutation and put its order back onto the 19 original operations."""
from pathlib import Path
import re
import sys

NAMES='low coefficient high input reference distance gain span error moment energy denominator adjustment response numerator ratio scaled residual score'.split()

def operations(path):
    text=Path(path).read_text().split('body:',1)[1]
    result=[]
    for line in text.splitlines():
        line=line.strip()
        if not line or line.startswith(('|','bb.','liveins:','RET','...')): continue
        op=line.split(' = ')[-1].split()[0]
        if op in ('COPY','MOV32r0'): continue
        # Kill flags can be cleared during scheduling. The op and all
        # registers and memory operands still have to match exactly.
        result.append(re.sub(r'\bkilled ', '', line))
    return result

def emit(order,source,destination):
    rows=source.splitlines()
    if len(rows)!=22 or not rows[1].endswith(' ordered i iiiii'): raise ValueError("unexpected input")
    lines=rows[:2]
    rename={v:v for v in range(5)}
    for old in order:
        fields=rows[2+old].split()
        args=[str(rename[int(x)]) for x in fields[3:]]
        lines.append(' '.join(fields[:3]+args))
        rename[5+old]=len(rename)
    lines.append('end '+str(rename[23]))
    destination.write_text('\n'.join(lines)+'\n')

def project():
    before=operations('fixed.mir')
    after=operations('fixed-after.mir')
    if len(set(before))!=19 or len(before)!=19 or sorted(before)!=sorted(after):
        raise ValueError('not a 19-op permutation')
    mnemonic=[s.split(' = ')[-1].split()[0] for s in before]
    expected={
        'MOV32rm':'load','MOV64rm':'load','LDRWui':'load','LDRXui':'load',
        'IMUL32rr':'mul','MADDWrrr':'mul','DIV32r':'div','UDIVWr':'div',
        'ADDWrr':'compute','ORRWri':'compute','SUBWrr':'compute',
        'SUB32rr':'compute','ADD32rr':'compute','OR32ri':'compute'}
    if any('MADDWrrr' in v and '$wzr' not in v for v in before):raise ValueError('fused multiply')
    text=Path('scene.flow').read_text()
    if [expected[k] for k in mnemonic]!=[s.split()[0] for s in text.splitlines()[2:-1]]:
        raise ValueError("unexpected operand selection")
    order=[before.index(line) for line in after]
    emit(order,text,Path('scheduled.flow'))
    print(' '.join(NAMES[i] for i in order))
    rows=['incoming_site\toutgoing_site\tname\tinstruction']
    for i,line in enumerate(before):
        rows.append(f'{i}\t{order.index(i)}\t{NAMES[i]}\t{line}')
    Path('permutation.tsv').write_text('\n'.join(rows)+'\n')

if __name__=='__main__':
    project()
