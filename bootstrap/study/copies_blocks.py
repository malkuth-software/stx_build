"""python3 copies_blocks.py TRACEDIR MODES

Copies after allocation, block by block, against LLVM's order, put down to what changed in the block."""
import collections,json,re,sys
from pathlib import Path
O=Path(sys.argv[1]); files=sorted({p.name.rsplit('.',2)[0] for p in O.glob('*.observe.json')})
def regions(weak):
    out=collections.defaultdict(lambda:[0,0,0,0])
    for l in weak:
        if not l.startswith('WEAK'): continue
        f=l.split(); b=int(f[2]); v=[int(x) for x in f[3:]]
        o=out[b]; o[0]+=v[5]; o[1]+=v[7]; o[2]+=v[9]; o[3]+=int(v[1]==0)
    return out
for m in sys.argv[2].split(','):
    t=collections.Counter(); n=collections.Counter()
    for f in files:
        base=json.loads((O/(f+'.observe.json')).read_text()); cur=json.loads((O/(f+'.'+m+'.json')).read_text())
        for fn,v in cur.items():
            b=base[fn]; rc,rb=regions(v['weak']),regions(b['weak'])
            for blk,(c,rl) in v['per'].items():
                c0,r0=b['per'].get(blk,[0,0]); d=c-c0
                x,y=rc[int(blk)],rb[int(blk)]
                if x[0]>y[0]: why='weak edge broken'
                elif x[1]>y[1] or x[2]>y[2]: why='physical copy displaced'
                elif x[1]<y[1] or x[2]<y[2]: why='physical copy displaced (less)'
                else: why='neither'
                won=' (a region won)' if x[3] else ' (no region won)'
                t[why+won]+=d; n[why+won]+=1 if d else 0; t['reloads '+why+won]+=rl-r0
                t['all']+=d; t['reloads all']+=rl-r0
    print('==',m,'copies after allocation minus LLVM order, by what changed in the block  [copies, blocks with a change]')
    for k in sorted(t):
        if not k.startswith('reloads'): print(f'  {k:50} {t[k]:+6d} {n[k]:6d}   reloads {t["reloads "+k]:+d}')
