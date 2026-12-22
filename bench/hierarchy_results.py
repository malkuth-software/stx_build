"""Reconcile both synthetic families. All prices are symbolic."""
import argparse
import json
from pathlib import Path


def read(folder,name):
    rows=[json.loads(line) for line in (folder/name).read_text().splitlines()]
    if [row['model'] for row in rows]!=['arm64','x86_64']:
        raise ValueError('expected exactly one row per model')
    return rows


def scenario(row,transfer):
    n=row['graphs']
    if not row['joint_bound']<=row['time_bound']<=n:
        raise ValueError('incorrect certificate counts')
    if not row['floor']<=row['after']<=row['before']:
        raise ValueError('unreconciled elapsed price')
    initial=row['before']
    final=row['after']
    if 'policy' in row:
        change=row['micro']+row['groups']+row['calls']
        if row['frames_complete']!=n or row['pairs_after']>row['pairs_before']:
            raise ValueError('incomplete or regressed transport')
        if row['root_gain']+row['inherited_only']!=row['faster']:
            raise ValueError('unattributed improvements')
        initial+=row['pairs_before']*transfer
        final+=row['pairs_after']*transfer
    else:
        change=row['outer_saving']+row['leaf_saving']
    if change!=row['before']-row['after']: raise ValueError('double charge')
    return dict(model=row['model'],graphs=n,nominal_pct=100*change/row['before'],
                with_transport_before=initial,with_transport_after=final,
                with_transport_pct=100*(initial-final)/initial,
                mean_solve_us=row['solve_ns']/n/1000)


def report(folder,transfer):
    if transfer<0: raise ValueError('invalid transport price')
    result={'transfer':transfer}
    for name in ('hierarchy-million','forest-resident','forest-frames','forest-million'):
        rows=read(folder,name+'.jsonl')
        for key in ('graphs','bodies','invocations','expanded_ops','digest'):
            if rows[0].get(key)!=rows[1].get(key): raise ValueError('incompatible populations')
        result[name]=[scenario(row,transfer) for row in rows]
    return result


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('folder',nargs='?',type=Path,default=Path(__file__).resolve().parents[1]/'evidence/hierarchy')
    p.add_argument('--pair',type=int,default=10,help='serial cost of one save plus its reload')
    a=p.parse_args()
    print(json.dumps(report(a.folder,a.pair),indent=2))
