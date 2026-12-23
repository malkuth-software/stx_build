"""Stalls of one traced stretch, read as a stream: stalls.py minor|o3 --marks SIMOUT < TRACE

The trace is gem5's own, between two marks (machine.py --trace N), whose
ticks are read from gem5's output (--marks) as they are printed: Exec and
MinorTrace on the in-order core, Exec and O3PipeView on the out-of-order ones.
Only aggregates are kept. Only instructions that commit count; work on a
wrong path is part of the wait it causes.

Each cycle of the stretch is working or stalled, never both, and each stalled
cycle is charged to exactly one instruction:

  out of order  A cycle in which nothing commits is stalled. It is charged to
                the oldest instruction that had not finished (executed) by
                the latest cycle from which it could still commit in this one,
                --lag cycles before; if every instruction up to the oldest
                uncommitted one had finished, to that one, as commit.
  in order      A cycle in which nothing issues is stalled. It is charged to
                the oldest instruction not yet issued, because an in-order
                core waits where it issues: everything behind that
                instruction waits with it. The cycles after the last issue,
                while the pipeline drains, are charged to drain.

The kind says what the charged instruction was waiting for then:
  mispredict    its fetch waited for a wrongly predicted branch to resolve
                (waited on: the branch)
  replay        fetched again after a squash that was not a branch's (O3)
  front end     not yet fetched or decoded (in order: not yet at Execute, which
                it reaches two cycles after leaving Fetch2), and no redirect
                pending
  full queue    fetched, but held behind an older instruction still in flight
                (waited on: that instruction, when the core says which)
  dependency    a source it reads was not ready (waited on: the writer, and
                the writer's own kind in brackets)
  issue         at the issue stage with its sources ready, but a unit, port or
                issue slot was not
  load L1, load L2, load memory, store forwarding, store, divide, multiply,
  float, pipeline
                its own operation was in progress. A load's level is read
                from its latency against --levels; a load that reads bytes
                one of the last 16 stores wrote is store forwarding.
  commit        finished, waiting to commit (O3)
"""
import argparse
from collections import deque
import heapq
import itertools
import json
import re
import sys

PERIOD=1000
BRANCH=re.compile(r'^(b|b\.\w+|bl|br|blr|ret|cbz|cbnz|tbz|tbnz)$')
CALL=re.compile(r'^(bl|blr)$')
REDIRECTS=('UnpredictedBranch','BadlyPredictedBranch','BadlyPredictedBranchTarget')
# A micro-op's index follows the symbol when there is one: 0x40 @f+8. 1 :
EXEC=re.compile(r'^\s*(\d+): \S+: (?:A\d+ )?T\d+ : (0x[0-9a-f]+)(?:\.\s*(\d+))?\s*(?:@(\S+?))?(?:\.\s*(\d+))?\s*:\s+(\S+)\s?([^:]*?)\s*: (\w+)\s*:(.*)$')
MINOR=re.compile(r'^\s*(\d+): \S+: MinorInst: id=(\S+) addr=(0x[0-9a-f]+) inst="[^"]*" class=(\w+) flags="[^"]*" srcRegs=(\S*) destRegs=(\S*)')
# Fetch2's output: instructions leave it here, and reach Execute two cycles
# later (Fetch2 to Decode and Decode to Execute take one cycle each).
ARRIVED=re.compile(r'^\s*(\d+): global: MinorTrace: inputIndex=\d+ havePC=\d+ predictionSeqNum=\d+ insts=\(([^)]*)\)')
TO_EXECUTE=2
REDIRECT=re.compile(r'^\s*(\d+): global: MinorTrace: branch=(\w+);[^,]*;(0x[0-9a-f]+);([^,]*),-')
# Cycles from issue to the end of Minor's unit pipelines (its defaults). A
# writer past this waits only to commit, behind something older. A load has
# no fixed latency.
MINOR_LATENCY={'pipeline':3,'multiply':3,'divide':9,'float':6,'store':1}
ADDRESS=re.compile(r'A=(0x[0-9a-f]+)')


def is_load(op): return op in ('MemRead','FloatMemRead') or 'Load' in op
def is_store(op): return op in ('MemWrite','FloatMemWrite') or 'Store' in op
def mnemonic(text): return text.split()[0] if text else ''


def size_of(text):
    """Bytes a memory instruction touches, from its mnemonic and registers."""
    words=text.replace(',',' ').split()
    if not words: return 8
    m=words[0]
    pair=2 if m.startswith(('ldp','stp','ldnp','stnp','ldaxp','stlxp')) else 1
    if m in ('ldrb','strb','ldrsb','ldurb','sturb','ldursb'): return 1
    if m in ('ldrh','strh','ldrsh','ldurh','sturh','ldursh'): return 2
    if m in ('ldrsw','ldursw'): return 4
    reg=words[1] if len(words)>1 else 'x'
    return {'w':4,'x':8,'q':16,'d':8,'s':4,'h':2,'b':1}.get(reg[0],8)*pair


class Stretch:
    def __init__(s,a):
        s.a,s.start,s.levels=a,a.start,a.levels
        s.working=0
        s.kinds={}
        s.pairs={}
        s.committed=0
        s.nops=0
        s.blocks={}
        s.block_branches={}
        s.block_calls={}
        s.block=[0,0,0]
        s.stores=deque(maxlen=16)

    def own(s,r,latency):
        op=r['op']
        if is_load(op):
            if r['forwarded']: return 'store forwarding'
            if latency<=s.levels[0]: return 'load L1'
            if latency<=s.levels[1]: return 'load L2'
            return 'load memory'
        if is_store(op): return 'store'
        if 'Div' in op or 'Sqrt' in op: return 'divide'
        if op=='IntMult': return 'multiply'
        if op.startswith(('Float','Simd')): return 'float'
        return 'pipeline'

    def charge(s,r,kind,cause):
        s.kinds[kind]=s.kinds.get(kind,0)+1
        key=(r['pc'],r['where'],r['text'],kind,cause)
        s.pairs[key]=s.pairs.get(key,0)+1

    def stall(s):
        """A stalled cycle ends the current block of work."""
        if s.block[0]:
            n,b,c=s.block
            s.blocks[n]=s.blocks.get(n,0)+1
            s.block_branches[b]=s.block_branches.get(b,0)+1
            s.block_calls[c]=s.block_calls.get(c,0)+1
            s.block=[0,0,0]

    def seen(s,r):
        """An instruction of the stretch, in program order."""
        s.committed+=1
        m=mnemonic(r['text'])
        if m=='nop': s.nops+=1
        s.block[0]+=1
        if BRANCH.match(m): s.block[1]+=1
        if CALL.match(m): s.block[2]+=1

    def forwarded(s,r):
        if not is_load(r['op']) or r['address'] is None: return False
        a,n=r['address'],size_of(r['text'])
        for b,m in s.stores:
            if a<b+m and b<a+n: return True
        return False

    def stored(s,r):
        if is_store(r['op']) and r['address'] is not None: s.stores.append((r['address'],size_of(r['text'])))

    def report(s):
        s.end=s.a.end
        total=(s.end-s.start)//PERIOD
        stalled=sum(s.kinds.values())
        pairs=sorted(s.pairs.items(),key=lambda kv:-kv[1])
        return {'cycles':total,'working':s.working,'stalled':stalled,'adds up':s.working+stalled==total,
                'committed':s.committed,'nops':s.nops,
                'kinds':dict(sorted(s.kinds.items(),key=lambda kv:-kv[1])),
                'pairs':[{'pc':k[0],'function':k[1],'instruction':k[2],'kind':k[3],'waited on':k[4],'cycles':v}
                         for k,v in pairs[:500]],
                'pairs total':len(pairs),
                'instructions between stalls':s.blocks,
                'branches between stalls':s.block_branches,
                'calls between stalls':s.block_calls}


def exec_record(line):
    m=EXEC.match(line)
    if not m: return None
    tick,pc,upc,where,upc_after,name,operands,op,rest=m.groups()
    upc=upc or upc_after
    a=ADDRESS.search(rest)
    return {'tick':int(tick),'pc':pc,'upc':int(upc or 0),'where':where or '?','text':(name+' '+operands).strip(),
            'op':op,'address':int(a[1],16) if a else None}


def regs(text):
    return tuple(r for r in text.split(',') if r and r!='z') if text else ()


def cycles_between(lo,hi):
    """Ticks of the cycles strictly between two ticks."""
    return range(lo+PERIOD,hi,PERIOD)


def minor(a,extra):
    s=Stretch(a)
    issued=deque()
    arrived={}                      # instruction id -> tick it reaches Execute
    names={}                        # instruction id -> address, recent ones
    redirects=deque()               # (tick, branch pc), oldest first
    registers={}
    writer={}                       # register -> record of its latest writer
    inflight=deque()                # recent records not yet committed at the latest issue
    state={'issue':a.start-PERIOD,'last':None}

    def place(r):
        i=r['issue']
        if i<a.start or i>=a.end: return
        last_issue=state['issue']
        if i>last_issue:
            while redirects and redirects[0][0]<last_issue: redirects.popleft()
            for t in cycles_between(last_issue,i):
                s.stall()
                kind=None
                if t<r['arrived']:
                    for rt,branch in redirects:
                        if rt<=t: kind=('mispredict',branch)
                    kind=kind or ('front end','-')
                if kind is None:
                    # The oldest instruction still in flight: in order, a
                    # writer that is done but cannot commit waits on it.
                    oldest=next((h for h in inflight if h['commit']>t),None)
                    for src in r['srcs']:
                        w=writer.get(src)
                        if w is not None and w['commit']>t:
                            done=w['issue']+MINOR_LATENCY.get(w['kind'],1<<40)*PERIOD
                            if t>=done and oldest is not None and oldest['order']<w['order'] and oldest['kind']!='pipeline':
                                kind=('full queue',f"{oldest['pc']} ({oldest['kind']})")
                            else:
                                kind=('dependency',f"{w['pc']} ({w['kind']})")
                            break
                if kind is None:
                    for h in inflight:
                        if h['commit']>t and h['kind']!='pipeline':
                            kind=('full queue',f"{h['pc']} ({h['kind']})"); break
                s.charge(r,*(kind or ('issue','-')))
            s.working+=1
            state['issue']=i
        s.seen(r)
        for d in r['dests']: writer[d]=r
        inflight.append(r)
        while inflight and inflight[0]['commit']<=i: inflight.popleft()
        state['last']=r

    for line in a.lines:
        if 'MinorInst' in line:
            m=MINOR.match(line)
            if m:
                issued.append((int(m[1]),int(m[3],16),m[4],regs(m[5]),regs(m[6]),arrived.pop(m[2].rsplit('.',1)[0],int(m[1]))))
                names[m[2]]=m[3]
                while len(names)>4096: del names[next(iter(names))]
            continue
        if 'havePC=' in line:
            m=ARRIVED.match(line)
            if m:
                for name in m[2].split(','):
                    if name!='-' and name not in arrived: arrived[name]=int(m[1])+TO_EXECUTE*PERIOD
                while len(arrived)>4096: del arrived[next(iter(arrived))]
            continue
        if 'branch=' in line:
            m=REDIRECT.match(line)
            # The redirect names the branch by id, and its new target by address.
            if m and m[2] in REDIRECTS: redirects.append((int(m[1]),names.get(m[4],'target '+m[3])))
            continue
        r=exec_record(line)
        if r is None: continue
        pc=int(r['pc'],16)
        # Wrong-path instructions issue but never commit.
        while issued and issued[0][1]!=pc: issued.popleft()
        if not issued:
            extra['unmatched']=extra.get('unmatched',0)+1
            continue
        tick,_,op,srcs,dests,came=issued.popleft()
        registers[f"{r['pc']}/{r['upc']}"]=(srcs,dests)
        r.update(issue=tick,commit=r['tick'],srcs=srcs,dests=dests,arrived=came,order=s.committed)
        r['forwarded']=s.forwarded(r)
        r['kind']=s.own(r,(r['commit']-tick)//PERIOD)
        s.stored(r)
        place(r)
    a.close()
    # From the last issue to the closing mark the pipeline drains.
    if state['last'] is not None:
        for t in cycles_between(state['issue'],a.end):
            s.stall(); s.charge(state['last'],'drain','-')
    extra['registers']=registers
    return s


def o3(a,extra):
    s=Stretch(a)
    table=json.load(open(a.registers)) if a.registers else {}
    pending=[]                      # heap of pipeline records by sequence number
    execs=deque()                   # Exec records, commit order
    window=[]                       # committed-path records in program order
    state={'squashed':0,'retire':a.start-PERIOD,'previous':None}
    written={}                      # register -> record of its latest writer
    writing=deque(maxlen=64)        # recent committed stores, oldest first

    def phase(j,t,before):
        """What record j, unfinished at tick t, was waiting for."""
        # After a squash, refetching and refilling the front end is the
        # squash's cost.
        if t<j['dispatch'] and j['squashed']:
            if before is not None and BRANCH.match(mnemonic(before['text'])): return 'mispredict',before['pc']
            return 'replay','-'
        if t<j['fetch']: return 'front end','-'
        if t<j['dispatch']:
            if t<j['fetch']+a.depth*PERIOD: return 'front end','-'
            # Held from dispatch: the oldest committed store still writing,
            # if any, holds the store queue.
            for w in writing:
                if w['store']>t: return 'full queue',f"{w['pc']} (store)"
            return 'full queue','-'
        if t<j['issue']:
            for src in j['srcs']:
                w=j['writers'].get(src)
                if w is not None and w['finish']>=t-PERIOD:
                    return 'dependency',f"{w['pc']} ({w['kind']})"
            return 'issue','-'
        return j['kind'],'-'

    def retire_first():
        r=window[0]
        if a.start<=r['retire']<a.end:
            if r['retire']>state['retire']:
                for cycle in cycles_between(state['retire'],r['retire']):
                    s.stall()
                    t=cycle-a.lag*PERIOD
                    j=0
                    while j<len(window) and window[j]['finish']<=t: j+=1
                    if j==0 or j>=len(window):
                        # Head unfinished (j==0), or none found ahead.
                        u=window[0] if j==0 else None
                        if u is None: s.charge(r,'commit','-')
                        else: s.charge(u,*phase(u,t,state['previous']))
                    else:
                        s.charge(window[j],*phase(window[j],t,window[j-1]))
                s.working+=1
                state['retire']=r['retire']
            s.seen(r)
        state['previous']=window.pop(0)

    def ready(rec):
        if rec['retire']==0:
            state['squashed']+=1
            return
        if not execs:
            extra['unmatched']=extra.get('unmatched',0)+1
            return
        r=execs.popleft()
        if int(r['pc'],16)!=rec['pc']: extra['mismatched']=extra.get('mismatched',0)+1
        r.update(rec)
        lag=(rec['retire']-rec['complete'])//PERIOD
        extra['least lag']=min(extra.get('least lag',lag),lag)
        # O3PipeView's complete is when an instruction executes; for a load
        # that is when it starts its access. Its data is back by the latest
        # cycle it could commit from.
        r['finish']=max(rec['complete'],rec['retire']-a.lag*PERIOD) if is_load(r['op']) else rec['complete']
        r['pc']=hex(rec['pc'])
        r['squashed']=state['squashed']
        state['squashed']=0
        srcs,dests=table.get(f"{r['pc']}/{r['upc']}",((),()))
        if f"{r['pc']}/{r['upc']}" not in table: extra['no registers']=extra.get('no registers',0)+1
        r['srcs']=srcs
        r['writers']={x:written[x] for x in srcs if x in written}
        r['forwarded']=s.forwarded(r)
        r['kind']=s.own(r,(r['finish']-r['issue'])//PERIOD)
        s.stored(r)
        for d in dests: written[d]=r
        if rec.get('store',0)>0:
            writing.append(r)
        while writing and writing[0]['store']<=r['retire']-4096*PERIOD: writing.popleft()
        window.append(r)
        # Keep enough younger instructions to find the oldest unfinished one.
        while len(window)>a.lookahead: retire_first()

    record=None
    for line in a.lines:
        if line.startswith('O3PipeView:'):
            f=line.rstrip('\n').split(':')
            if f[1]=='fetch':
                record={'fetch':int(f[2]),'pc':int(f[3],16),'upc':int(f[4]),'seq':int(f[5])}
            elif record is not None:
                record[f[1]]=int(f[2])
                if f[1]=='retire':
                    # retire:TICK:store:TICK, the second when a store's write is done
                    if len(f)>4 and f[3]=='store': record['store']=int(f[4])
                    heapq.heappush(pending,(record['seq'],record))
                    record=None
                    # Records leave the core a little out of order.
                    while len(pending)>4096: ready(heapq.heappop(pending)[1])
            continue
        r=exec_record(line)
        if r is not None: execs.append(r)
    a.close()
    while pending: ready(heapq.heappop(pending)[1])
    while window: retire_first()
    if state['previous'] is not None:
        for t in cycles_between(state['retire'],a.end):
            s.stall(); s.charge(state['previous'],'drain','-')
    return s


def main():
    p=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('core',choices=('minor','o3'))
    p.add_argument('--marks',required=True,help="gem5's output, where machine.py prints each mark's tick")
    p.add_argument('--mark',type=int,default=1,help='mark that opens the stretch')
    p.add_argument('--levels',default='6,40',help='largest load latency, in cycles, still answered by L1, by L2')
    p.add_argument('--depth',type=int,default=8,help='O3 cycles from fetch to dispatch that count as front end')
    p.add_argument('--lag',type=int,default=2,help='O3 cycles from finishing to committing, at least')
    p.add_argument('--lookahead',type=int,default=600,help='O3 instructions held to find the oldest unfinished')
    p.add_argument('--registers',help='registers of each instruction, from a Minor run (O3 only)')
    p.add_argument('--save-registers',help='write the registers seen (Minor only)')
    p.add_argument('--out',required=True)
    a=p.parse_args()
    a.levels=[int(x) for x in a.levels.split(',')]

    def tick(n):
        for line in open(a.marks):
            w=line.split()
            if len(w)==4 and w[0]=='mark' and int(w[1])==n: return int(w[3])
        raise SystemExit(f'mark {n} is not in {a.marks}')
    # The opening mark is printed before the first traced line.
    first=sys.stdin.readline()
    a.start=tick(a.mark)
    a.end=1<<62

    def close():
        a.end=tick(a.mark+1)
    a.close=close
    a.lines=itertools.chain([first],sys.stdin)
    extra={}
    s=(minor if a.core=='minor' else o3)(a,extra)
    registers=extra.pop('registers',None)
    if a.save_registers and registers is not None: json.dump(registers,open(a.save_registers,'w'))
    result=s.report()
    result.update(extra)
    json.dump(result,open(a.out,'w'),indent=1)
    print(f"cycles {result['cycles']} = working {result['working']} + stalled {result['stalled']}:",
          'adds up' if result['adds up'] else 'DOES NOT ADD UP')
    print('committed',result['committed'],'nops',result['nops'],extra)
    for k,v in result['kinds'].items(): print(f'  {k:18} {v}')
    for q in result['pairs'][:6]: print('  ',q['cycles'],q['kind'],q['pc'],q['function'],q['instruction'],'<-',q['waited on'])


if __name__=='__main__':
    main()
