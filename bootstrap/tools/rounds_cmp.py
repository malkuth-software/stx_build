"""rounds_cmp.py WORK : compare every Ninja output of rounds two and three against round one.

WORK is the directory tools/rounds.py built in. Round three must equal round
one byte for byte; round two shows what the shaping compiler changed.
"""
import filecmp
from pathlib import Path
import sys

W=Path(sys.argv[1]).resolve()
first=W/'round-1/tree'


def outputs(tree):
    names=set()
    for line in (tree/'.ninja_log').read_text().splitlines()[1:]:
        p=Path(line.split('\t')[3])
        names.add(str(p.relative_to(W/'tree')) if p.is_absolute() else str(p))
    return names


A=outputs(first)
for n in ('round-3','round-2'):
    t=W/n/'tree'; B=outputs(t); differ=[]; missing=0
    for x in sorted(A|B):
        p,q=first/x,t/x
        if p.is_symlink() or q.is_symlink(): same=p.is_symlink() and q.is_symlink() and p.readlink()==q.readlink()
        elif not p.exists() or not q.exists(): missing+=1; same=p.exists()==q.exists()
        else: same=filecmp.cmp(p,q,shallow=False)
        if not same: differ.append(x)
    print(n,'outputs',len(A|B),'different',len(differ),'objects different',sum(x.endswith('.o') for x in differ),
          'missing on either side',missing,differ[:5] if n=='round-3' else '')
