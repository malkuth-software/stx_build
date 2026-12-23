"""Stalls of one stretch on several cores, side by side.

compare_stalls.py CORE=stalls.json ... [--top N]

Prints, per core, the check that cycles add up, the stalled cycles by kind,
the distribution of work between stalls, and the costliest pairs. Then the
costly instructions on every core and on one only.

Cores charge the same wait differently: the in-order core charges the reader
that waits to issue (dependency on a load), the out-of-order core the load
still in flight. To compare them, a pair is reduced to the instruction whose
cost was waited for: the one waited on when there is one, else the charged
instruction itself. Same binary, so the addresses agree.
"""
import argparse
import json


def cost_of(pair):
    """The instruction whose cost a stalled cycle is, and the kind of cost."""
    on=pair['waited on']
    if on and on!='-' and not on.startswith('target'):
        pc,_,kind=on.partition(' ')
        return pc,(kind.strip('()') or pair['kind'])
    return pair['pc'],pair['kind']


def quantiles(histogram,qs=(0.1,0.25,0.5,0.75,0.9,0.99)):
    items=sorted((int(k),v) for k,v in histogram.items())
    total=sum(v for _,v in items)
    out=[]
    for q in qs:
        seen=0
        for k,v in items:
            seen+=v
            if seen>=q*total:
                out.append(k); break
    return total,out


def main():
    p=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('runs',nargs='+',help='CORE=path of stalls.json')
    p.add_argument('--top',type=int,default=20)
    a=p.parse_args()
    runs={}
    for item in a.runs:
        core,_,path=item.partition('=')
        runs[core]=json.load(open(path))
    costs={}
    for core,r in runs.items():
        print(f"== {core}: cycles {r['cycles']} = working {r['working']} + stalled {r['stalled']}",
              'adds up' if r['adds up'] else 'DOES NOT ADD UP',f"; committed {r['committed']}, nops {r['nops']}")
        for k,v in r['kinds'].items(): print(f'   {k:18} {v:>12} {100*v/r["cycles"]:6.2f}%')
        n,q=quantiles(r['instructions between stalls'])
        print(f'   {n} stretches of work; instructions between stalls at 10/25/50/75/90/99%: {q}')
        print('   branches in a stretch at the same points:',quantiles(r['branches between stalls'])[1],
              '; calls:',quantiles(r['calls between stalls'])[1])
        for pair in r['pairs'][:a.top]:
            print(f"   {pair['cycles']:>9} {pair['kind']:16} {pair['pc']} {pair['function']:40.40} {pair['instruction']:28.28} <- {pair['waited on']}")
        found={}
        for pair in r['pairs']:
            key=cost_of(pair)
            found[key]=found.get(key,0)+pair['cycles']
        costs[core]=found
    tops={core:{k for k,_ in sorted(f.items(),key=lambda kv:-kv[1])[:a.top]} for core,f in costs.items()}
    every=set.intersection(*tops.values()) if tops else set()
    print(f'== costly on every core (top {a.top} of each):')
    for k in sorted(every,key=lambda k:-sum(costs[c].get(k,0) for c in costs)):
        print('  ',k[0],k[1],' '.join(f'{c}={costs[c].get(k,0)}' for c in costs))
    for core in tops:
        only=tops[core]-set.union(*(tops[c] for c in tops if c!=core)) if len(tops)>1 else set()
        print(f'== costly only on {core}:')
        for k in sorted(only,key=lambda k:-costs[core][k]): print('  ',k[0],k[1],costs[core][k])


if __name__=='__main__':
    main()
