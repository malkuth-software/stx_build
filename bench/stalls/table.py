"""Summarize a held-out sweep as Markdown. Usage: table.py DIRECTORY"""
from pathlib import Path
import re
import sys

METHODS=('scramble','windows29','islands29','site','site-repeated','stall-blocks','blocks-blind')


def read(path):
    head,rows,islands={},{},None
    for line in path.read_text().splitlines():
        words=line.split()
        if 'sites=' in line:
            head=dict(re.findall(r'(\w+)=(\S+)',line))
            head['arch']=words[0]
            head['order']=' '.join(words[3:5])
        elif words[0]=='islands:':
            islands=(int(words[1]),int(words[4]),int(words[6]))
        elif words[0] in METHODS:
            row={}
            for name in ('finish','fits','best','faster','long','mixed','ns/site'):
                if name in words: row[name]=int(words[words.index(name)+1])
            row['real']=words[words.index('real')+1].lstrip('x')
            at=words.index('vs-repeated')
            row['duel']=words[at+1]+' '+words[at+2]
            rows[words[0]]=row
    return head,rows,islands


def key(item):
    head=item[0]
    return head['arch'],int(head['sites']),int(head['density']),head['order'],int(head['endless'])


def known(cases,title,least,most):
    print(f'\n{title}\n')
    print('| Machine | Sites | Fill | Disorder | Scramble | Windows | Islands | Site | Site, repeated | Stall blocks | Blocks against repeated | At the bound, site and blocks | ns per site, site and blocks |')
    print('|---|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|')
    for head,rows,_ in cases:
        if head['endless']!='0' or 'shuffle' in head['order'] or not least<=int(head['sites'])<=most: continue
        floor=int(head['floor'])
        ratios=' | '.join(f"{rows[m]['finish']/floor:.3f}" for m in METHODS[:6])
        site,block=rows['site'],rows['stall-blocks']
        print(f"| {head['arch']} | {head['sites']} | {head['density']}% | {head['order']} | {ratios} | {block['duel']} | "
              f"{site['best']}, {block['best']} | {site['ns/site']}, {block['ns/site']} |")


def main(folder):
    cases=sorted((read(path) for path in Path(folder).glob('*.txt')),key=key)
    known(cases,'Windows of 10 to 100 sites, 1,000 scenes each',0,100)
    known(cases,'Larger windows, 100 scenes each (300 of 300 sites, 30 of 3,000)',101,1<<30)
    print('\nScenes that arrive far over the budget (full shuffles, 100 each). Fitting orders, and their finish:\n')
    print('| Machine | Fill | Islands fit | Site fits | Repeated fits | Blocks fit | Site | Site, repeated | Stall blocks |')
    print('|---|---:|---:|---:|---:|---:|---:|---:|---:|')
    for head,rows,_ in cases:
        if head['endless']!='0' or 'shuffle' not in head['order']: continue
        counts=' | '.join(str(rows[m]['fits']) for m in ('islands29','site','site-repeated','stall-blocks'))
        real=' | '.join(f"{float(rows[m]['real']):.3f}" for m in ('site','site-repeated','stall-blocks'))
        print(f"| {head['arch']} | {head['density']}% | {counts} | {real} |")
    totals=[sum(islands[k] for _,_,islands in cases) for k in range(3)]
    print('\nIslands: {:,} windows proposed, {:,} reordered, {:,} kept.\n'.format(*totals))
    print('| Machine | Disorder | Unknown loads | Delays | Scramble | Islands | Site | Stall blocks | Blocks, not told |')
    print('|---|---|---:|---|---:|---:|---:|---:|---:|')
    for head,rows,_ in cases:
        if head['endless']=='0': continue
        for name,label in (('finish','short'),('mixed','half long'),('long','long')):
            values=' | '.join(str(rows[m][name]) for m in ('scramble','islands29','site','stall-blocks','blocks-blind'))
            print(f"| {head['arch']} | {head['order']} | {head['endless']}% | {label} | {values} |")


main(sys.argv[1])
