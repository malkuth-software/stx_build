#!/usr/bin/env python3
"""Compare whole compiler builds after normalizing their two build prefixes."""
import argparse
import json
from pathlib import Path
import shlex


def index(folder,overlay):
    commands=json.loads((folder/'compile_commands.json').read_bytes())
    found={}
    overlays=0
    for row in commands:
        def relative(line):
            return line.replace(str(folder),'@BUILD@')
        args=shlex.split(row['command'])
        if '-ivfsoverlay' in args:
            i=args.index('-ivfsoverlay')
            if not overlay or args[i+1]!=str(overlay): raise ValueError('unexpected overlay')
            del args[i:i+2]
            overlays+=1
        out=relative(row['output'])
        if out in found: raise ValueError('duplicate build output')
        found[out]=(relative(row['directory']),relative(row['file']),[relative(f) for f in args])
    return found,overlays


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for k in ('stock','candidate','overlay','summary'): p.add_argument(k,type=Path)
    a=p.parse_args()
    stock,_=index(a.stock.resolve(),None)
    trial,dy=index(a.candidate.resolve(),a.overlay.resolve())
    keys=set(stock)|set(trial)
    changed=sorted(k for k in keys if stock.get(k)!=trial.get(k))
    if changed:
        for key in changed[:3]:
            print(key)
            if key in stock and key in trial:
                print('removed',set(stock[key][2])-set(trial[key][2]))
                print('added',set(trial[key][2])-set(stock[key][2]))
        raise ValueError(str(len(changed))+' inconsistent compilation commands')
    if not dy: raise ValueError('no changes under test')
    result=dict(commands=len(keys),trial_overlay_commands=dy,other_differences=len(changed))
    with a.summary.open('x') as dest: json.dump(result,dest,indent=2)
    print(result)


if __name__=='__main__': main()
