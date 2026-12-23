#!/usr/bin/env python3
"""Inspect a named candidate from one unit's observed workload, without source text.

Symbol must match the exact IR name. Supply a private result directory from
the recursive command. The selection includes local prices and frame counts.
The output is a review aid, never a proof that the proposed move is legal.
"""
import argparse
import json
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from stx.rollup import observations,witness


def find(path,unit,symbol):
    selected=None
    seen=set()
    for row in observations(path/'observed.jsonl'):
        if row['unit']!=unit or row['symbol']!=symbol: continue
        seen.add(row['function'])
        if selected is None or row['macro_saving']>selected['macro_saving']:
            selected=row
    if not selected or len(seen)!=1: raise ValueError('expected one observed definition')
    return dict(unit=unit,function=selected['function'],symbol=symbol,
                block=selected['block'],review=witness(selected),
                original_frames=selected.get('frames_before'),selected_frames=selected.get('frames_after'))


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('result',type=Path)
    p.add_argument('unit',type=int)
    p.add_argument('symbol')
    a=p.parse_args()
    print(json.dumps(find(a.result,a.unit,a.symbol),indent=2))
