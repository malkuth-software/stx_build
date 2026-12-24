# Who assigns the registers, on twelve Clang files (docs/registers.md).
#
# usage: registers.py static [--verify] | time [rounds]
#   static  every file under the four versions: static instructions by kind
#           from the objects, and per function the allocator's copies,
#           spills and reloads, who allocated it, and the callee-saved
#           registers it writes (the study pass of registers.cpp). With
#           --verify LLVM's machine verifier runs after every pass.
#   time    the compiler's own retired instructions and cycles per file
#           (the measure tool of the earlier judge), without study output.
#
# The versions are order x allocator. Stock order is STX_SHAPING=demands,
# which prices and moves nothing, as in the earlier why.py; Priroda's order
# adds the machine stage. Run on the M4 with env.sh sourced.
import collections,json,os,re,shlex,subprocess,sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
W=Path(os.environ['W']); S=Path(os.environ['STOCK']); CC=Path(os.environ.get('REGISTERS_CC',str(W/'shaper/clang-23'))); OUT=W/os.environ.get('REGISTERS_OUT','study'); OUT.mkdir(exist_ok=True)
INDEX='/Volumes/Storage/priroda/boot/work/feedback/index.bin'
MEASURE='/Volumes/Storage/priroda/boot/work/pmu/measure'
WANT=['Lex/Lexer.cpp','Lex/PPExpressions.cpp','Basic/Diagnostic.cpp','Parse/ParseExpr.cpp','CodeGen/CGExpr.cpp',
      'Support/APInt.cpp','Analysis/ValueTracking.cpp','IR/Verifier.cpp','CodeGen/MachineScheduler.cpp','AST/Decl.cpp',
      'Sema/SemaStmt.cpp','MC/MCAssembler.cpp']
# Orders: off is no machine stage; before is the machine stage as it was
# before 2026-12-23 (incoming order kept where the plan lost, moves not
# priced); a lets LLVM order the regions the plan does not win; b also
# refuses plans that cost the allocator moves; the default is the current
# machine stage.
# c places backwards and slides in place of the engine's planner, with the
# attempts spent where the pressure is (c-even: spread evenly).
ORDER={'off':dict(STX_SHAPING='demands'),
       'before':dict(STX_SHAPING='demands',STX_READY='live',STX_STUDY='astra,keep-incoming,moves-free'),
       'a':dict(STX_SHAPING='demands',STX_READY='live',STX_STUDY='astra,moves-free'),
       'b':dict(STX_SHAPING='demands',STX_READY='live',STX_STUDY='astra'),
       'c':dict(STX_SHAPING='demands',STX_READY='live',STX_STUDY='no-bunch',STX_SLIDE_PROFILE='1'),
       'c-even':dict(STX_SHAPING='demands',STX_READY='live',STX_STUDY='no-bunch,slide-even',STX_SLIDE_PROFILE='1'),
       'd':dict(STX_SHAPING='demands',STX_READY='live',STX_SLIDE_PROFILE='1')}
KINDS=['copy','pair','subs','fusion']
# price: LLVM's greedy unchanged, each function's price written for floor;
# floor: the third version keeping greedy wherever greedy costs no more in
# the same model (prices from the price run in the same order).
ALLOC={'greedy':{},'own':dict(STX_REGISTERS='own'),'loops':dict(STX_REGISTERS='loops'),'budget':dict(STX_REGISTERS='budget'),
       'price':dict(STX_REGISTERS='price'),'floor':dict(STX_REGISTERS='budget')}
PICK=[x.split(':')[1].split(',') for x in sys.argv[2:] if x.startswith('versions:')]
VERSIONS=[tuple(v.split('+')) for v in PICK[0]] if PICK else [('off','greedy'),('before','greedy'),('a','greedy'),('b','greedy'),('c','greedy'),('c-even','greedy')]
db=json.loads((S/'compile_commands.json').read_text())
ROWS={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in WANT}
clean={k:v for k,v in os.environ.items() if not k.startswith('STX_')}
# Study switches given as NAME=value on the command line join every job.
EXTRA=dict(x.split('=',1) for x in sys.argv[2:] if '=' in x and not x.startswith('versions:'))
TAG=''.join('-'+v for v in EXTRA.values())


def command(w,out,extra):
    r=ROWS[w]; c=shlex.split(r['command'])
    c[c.index('-o')+1]=str(out); c[0]=str(CC); c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
    return [*c,*extra],r['directory']


def environment(o,a,stats,tag):
    # The IR stage writes its counters into a directory of its own per job.
    st=OUT/('st-'+tag); st.mkdir(exist_ok=True)
    e=dict(clean,STX_NESTED=INDEX,STX_SHAPE_STATS=str(st),**ORDER[o],**ALLOC[a],**EXTRA)
    if stats: e['STX_REGISTERS_STATS']='1'
    if a=='price': e['STX_REGISTERS_PRICES']=str(OUT/f'prices-{o}')
    if a=='floor': e['STX_REGISTERS_GREEDY_PRICES']=str(OUT/f'greedy-{o}.prices')
    return e


def prepare_prices(versions):
    # Greedy's prices, per order a floor version uses: every file once under
    # price, the files joined into one table.
    orders=sorted({o for o,a in versions if a=='floor'})
    if not orders: return
    for o in orders:
        d=OUT/f'prices-{o}'
        if d.exists():
            for f in d.glob('*'): f.unlink()
        d.mkdir(exist_ok=True)
    def one(job):
        w,o=job; obj=OUT/f"price-{w.replace('/','_')}.{o}.o"
        c,d=command(w,obj,[])
        subprocess.run(['nice',*c],cwd=d,env=environment(o,'price',False,obj.stem),check=True,capture_output=True)
        obj.unlink()
    with ThreadPoolExecutor(4) as x: list(x.map(one,[(w,o) for w in WANT for o in orders]))
    for o in orders:
        with open(OUT/f'greedy-{o}.prices','w') as table:
            for f in sorted((OUT/f'prices-{o}').glob('*.prices')): table.write(f.read_text())


def kinds(obj):
    d=subprocess.run(['llvm-objdump','-d','--no-show-raw-insn','--no-leading-addr','--symbolize-operands',obj],capture_output=True,text=True,check=True).stdout
    ops=collections.Counter()
    for line in d.splitlines():
        # Branch targets, which --symbolize-operands names <L0>: and so on:
        # the blocks control reaches other than by falling through.
        if re.match(r'^<L\d+>:',line.strip()): ops['(targets)']+=1; continue
        t=line.split()
        if not t or t[0].endswith(':') or line.startswith('Disassembly') or line.startswith('<'): continue
        mn=t[0]
        if mn=='mov' and len(t)>2 and t[2].rstrip(',').startswith(('x','w')) and t[1][0] in 'xw': mn='mov reg'
        if mn=='fmov' and len(t)>2 and t[1][0] in 'dsh' and t[2][0] in 'dsh': mn='fmov reg'
        if mn in('str','stur','ldr','ldur','stp','ldp') and 'sp' in line.split('[')[-1][:4]: mn+=' [sp]'
        ops[mn]+=1
    return ops


def static(job):
    w,o,a,verify=job
    obj=OUT/f"{w.replace('/','_')}.{o}.{a}.o"
    c,d=command(w,obj,['-mllvm','-verify-machineinstrs'] if verify else [])
    import time
    began=time.monotonic()
    p=subprocess.run(['nice',*c],cwd=d,env=environment(o,a,True,obj.stem),capture_output=True,text=True)
    elapsed=time.monotonic()-began
    if p.returncode: raise RuntimeError(f'{w} {o} {a} failed:\n'+p.stderr[-4000:])
    functions={}; totals={}; slide=collections.Counter(); spread=collections.Counter(); per={}; loops={}; planned={}
    for line in p.stderr.splitlines():
        t=line.split()
        if t and t[0]=='SLIDE':
            bar=t.index('|')
            n,budget,att,acc,hot,cold,start,finish,verdict=(int(x) for x in t[3:bar])
            if bar+1<len(t) and t[bar+1]=='bunch':
                end=t.index('|',bar+1)
                fields=t[bar+2:end]
                for kind,group in zip(KINDS,fields[:4]):
                    for name,x in zip(('offered','bound','taken','size','order','cycle'),group.split(',')):
                        slide[f'bunch {kind} {name}']+=int(x)
                slide['cars']+=int(fields[4]); slide['members']+=int(fields[5]); slide['vanishing']+=int(fields[6])
                bar=end
            slide.update(regions=1,budget=budget,attempts=att,accepted=acc,hot=hot,cold=cold,start=start,finish=finish,won=int(verdict==0))
            f=per.setdefault(t[1],collections.Counter()); f.update(regions=1,attempts=att,accepted=acc)
            for pt in t[bar+1:]:
                live,over,wait,score,tries=(int(x) for x in pt.split(','))
                b='flat 0-1' if score<2 else 'warm 2-3' if score<4 else 'hot 4-7' if score<8 else 'peak 8+'
                spread[(b,'places')]+=1; spread[(b,'tries')]+=tries
                f.update(places=1,over=int(over>0),wait=wait)
            continue
        if t and t[0]=='STX-ALLOC':
            at=t.index('csr')
            functions[t[2]]=dict(who=t[1],copies=int(t[3]),spills=int(t[4]),reloads=int(t[5]),folded_spills=int(t[6]),
                                 folded_reloads=int(t[7]),weighted_copies=int(t[8]),weighted_spills=int(t[9]),
                                 weighted_reloads=int(t[10]),csr=t[at+1:],
                                 price=int(t[t.index('price')+1]),remat=int(t[t.index('remat')+1]),
                                 allocated_csr=int(t[t.index('allocated_csr')+1]))
        elif t and t[0]=='STX-REGISTERS':
            for k,v in zip(t[1::2],t[2::2]): totals[k]=totals.get(k,0)+int(v)
        elif t and t[0]=='STX-MOVES':
            for k,v in zip(t[1::2],t[2::2]): totals['moves_'+k]=totals.get('moves_'+k,0)+int(v)
        elif t and t[0]=='STX-BUDGET':
            rest=t[3:]
            planned[t[1]]=dict(status=t[2],**{k:int(v) for k,v in zip(rest[0::2],rest[1::2])})
        elif t and t[0]=='STX-LOOPS':
            loops[t[1]]={k:int(v) for k,v in zip(t[2::2],t[3::2])}
        elif t and t[0]=='STX-LOOPS-INSIDE':
            totals.setdefault('inside_list',[]).append(t[1:])
        elif t and t[0]=='STX-REGISTERS-ABANDONED':
            totals.setdefault('abandoned_list',[]).append(t[1:])
    return dict(file=w,order=o,alloc=a,kinds=kinds(obj),functions=functions,totals=totals,slide=dict(slide),loops=loops,budget=planned,elapsed=elapsed,
                spread={f'{k[0]}|{k[1]}':v for k,v in spread.items()},per={k:dict(v) for k,v in per.items()},
                digest=subprocess.check_output(['shasum','-a','256',obj],text=True).split()[0])


def timed(job):
    w,o,a,k=job
    obj=OUT/f"t-{w.replace('/','_')}.{o}.{a}.{k}.o"; cnt=Path(str(obj)+'.counter')
    obj.unlink(missing_ok=True); cnt.unlink(missing_ok=True)
    c,d=command(w,obj,[])
    subprocess.run([MEASURE,*c],cwd=d,env=environment(o,a,False,obj.stem),check=True,capture_output=True)
    f=cnt.read_text().split(); obj.unlink(); cnt.unlink()
    return dict(file=w,order=o,alloc=a,round=k,instructions=int(f[1]),cycles=int(f[2]))


def pct(a,b): return 100.0*(a/b-1.0) if b else 0.0


def report_static(res):
    K={v:collections.Counter() for v in VERSIONS}; A={v:collections.Counter() for v in VERSIONS}
    T={v:collections.Counter() for v in VERSIONS}; F={}
    for r in res:
        v=(r['order'],r['alloc']); K[v].update(r['kinds'])
        for k,x in r['totals'].items():
            if k not in ('abandoned_list','inside_list'): T[v][k]+=x
        T[v]['elapsed']+=r.get('elapsed',0.0)
        for name,f in r['functions'].items():
            F[(v,r['file'],name)]=f
            for k in('copies','spills','reloads','folded_spills','folded_reloads','weighted_copies','weighted_spills','weighted_reloads'):
                A[v][(f['who'],k)]+=f[k]
            A[v][(f['who'],'functions')]+=1
    base=VERSIONS[0]; tb=sum(K[base].values())
    print('static instructions, all twelve objects')
    print(f"{'':24}"+''.join(f"{o+'+'+a:>18}" for o,a in VERSIONS))
    print(f"{'total':24}"+''.join(f"{sum(K[v].values()):>10} {pct(sum(K[v].values()),tb):+6.2f}%" for v in VERSIONS))
    fixed=['mov reg','subs','cmp','ldp','stp','ldp [sp]','stp [sp]','ldr [sp]','str [sp]','nop','(targets)','b']
    for k in fixed: print(f"{k:24}"+''.join(f"{K[v][k]:>10} {K[v][k]-K[base][k]:+7}" for v in VERSIONS))
    BR=('b','cbz','cbnz','tbz','tbnz','br')
    def branches(c):
        n=0
        for k,x in c.items():
            if k in BR or k.startswith('b.'): n+=x
        return n
    print(f"{'branches (all kinds)':24}"+''.join(f"{branches(K[v]):>10} {branches(K[v])-branches(K[base]):+7}" for v in VERSIONS))
    fixed+=['cbz','cbnz','tbz','tbnz','br']
    print('  largest other changes')
    keys=[k for k in sorted(set().union(*K.values()),key=lambda k:-max(abs(K[v][k]-K[base][k]) for v in VERSIONS)) if k not in fixed][:10]
    for k in keys: print(f"{k:24}"+''.join(f"{K[v][k]:>10} {K[v][k]-K[base][k]:+7}" for v in VERSIONS))
    print('\nallocator counts by who allocated the function (greedy counts its remarks the same way)')
    for v in VERSIONS:
        for who in('greedy','own','loops','budget','abandoned'):
            n=A[v][(who,'functions')]
            if not n: continue
            print(f"  {v[0]+'+'+v[1]:16} {who:9} functions {n:6}  "+'  '.join(f"{k} {A[v][(who,k)]}" for k in('copies','spills','reloads','folded_spills','folded_reloads'))
                  +'  weighted (visits per entry) '+'  '.join(f"{k[9:]} {A[v][(who,k)]/256:.1f}" for k in('weighted_copies','weighted_spills','weighted_reloads')))
    print('\nmachine stage: winning plans priced for moves, refused, moves counted (plan, LLVM-like reference)')
    for v in VERSIONS:
        t=T[v]
        if t['moves_regions']: print(f"  {v[0]+'+'+v[1]:16} regions {t['moves_regions']} refused {t['moves_refused']} planned {t['moves_planned']} reference {t['moves_reference']}")
    print('\nslide: budget and attempts, and how the attempts spread against the pressure score of the places')
    for v in VERSIONS:
        S=collections.Counter(); P=collections.Counter()
        for r in res:
            if (r['order'],r['alloc'])!=v: continue
            S.update(r.get('slide',{})); P.update(r.get('spread',{}))
        if not S: continue
        if S['cars']:
            print(f"  {v[0]+'+'+v[1]:16} cars {S['cars']} members {S['members']} copies priced as vanishing {S['vanishing']}")
            for kind in KINDS:
                print(f"      {kind:7} "+' '.join(f"{name} {S[f'bunch {kind} {name}']}" for name in ('offered','bound','taken','size','order','cycle')))
        print(f"  {v[0]+'+'+v[1]:16} regions {S['regions']} won {S['won']} budget {S['budget']} attempts {S['attempts']} accepted {S['accepted']} (hot {S['hot']} cold {S['cold']}) price {S['start']} -> {S['finish']}")
        for b in ('flat 0-1','warm 2-3','hot 4-7','peak 8+'):
            pl=P[b+'|places']; tr=P[b+'|tries']
            if pl: print(f"      {b:9} places {pl:8}  attempts {tr:8}  per place {tr/pl:.2f}")
    print('\nPriroda allocator: functions taken, left to greedy, abandoned')
    for v in VERSIONS:
        if v[1]=='greedy': continue
        t=T[v]; left=t['left_assembly']+t['left_class']+t['left_size']
        print(f"  {v[0]:8} functions {t['functions']} handled {t['handled']} left {left} ({100.0*left/max(1,t['functions']):.2f}%: asm {t['left_assembly']} class {t['left_class']} size {t['left_size']})"
              f" abandoned {t['abandoned']} ({100.0*t['abandoned']/max(1,t['functions']):.2f}%, kept {t['abandoned_added']} instructions, {t['abandoned_merged']} merges)")
        print('     '+' '.join(f"{k} {t[k]}" for k in('taken','preferred','merged','refused_value','refused_class','refused_lanes','evicted','moved','split','spilled','recolored','carved','regions')))
        if v[1]=='loops':
            print('     '+' '.join(f"{k} {t[k]}" for k in('left_lanes','tiles','flattened','edges','entry_unsplit','pieces','through','edge_copies','inside','held','entry_needs','exit_needs','tile_spills','tile_reloads','memory','absorbed','overran')))
            for r in res:
                if (r['order'],r['alloc'])!=v: continue
                for name,c in sorted(r['loops'].items()):
                    if c.get('inside',0) or c.get('flattened',0) or c.get('entry_unsplit',0) or c.get('left_lanes',0):
                        print(f"       {r['file']:24} {name[:70]:70} inside {c.get('inside',0)} flattened {c.get('flattened',0)} entry_unsplit {c.get('entry_unsplit',0)} left_lanes {c.get('left_lanes',0)}")
    print('\ncallee-saved registers: functions Priroda allocated that write one greedy did not, same order')
    for o,al in sorted({v for v in VERSIONS if v[1]!='greedy'}):
        more=0; fewer=0; regs=0; seen=0
        for (v,w,name),f in F.items():
            if v!=(o,al) or f['who']!=al: continue
            g=F.get(((o,'greedy'),w,name))
            if not g: continue
            seen+=1; extra=set(f['csr'])-set(g['csr'])
            if extra: more+=1; regs+=len(extra)
            if set(g['csr'])-set(f['csr']): fewer+=1
        print(f"  {o+'+'+al:12} of {seen} functions: {more} write {regs} callee-saved registers greedy left alone; {fewer} leave one greedy wrote")
    by_function(F)
    budget_report(res,F)


NAMED=('moveFrom','FlattenAccessAndTypeLValue','APIntOps3pow','ActOnFinishSwitchStmt')


def budget_report(res,F):
    # The third version: statuses, the bounds per function against greedy's
    # cost in the same model (weighted spills and reloads, and two
    # instructions per callee-saved register written), compile time.
    for v in VERSIONS:
        if v[1] not in ('budget','floor'): continue
        status=collections.Counter(); B={}
        for r in res:
            if (r['order'],r['alloc'])!=v: continue
            for n,c in r.get('budget',{}).items(): status[c['status']]+=1; B[(r['file'],n)]=c
        print(f'\n{v[1]} {v[0]}: functions by status',dict(sorted(status.items())))
        tot=collections.Counter()
        for c in B.values():
            for k in ('raises','stores','remats','remat_weight','forced','forced_weight','moved','extra','dead','solves','tries'): tot[k]+=c.get(k,0)
        print('  totals',dict(tot))
        rows=[]; bad=0; floor=[]
        for (w,n),c in B.items():
            if c['status']!='ok': continue
            g=F.get(((v[0],'greedy'),w,n))
            if not g: continue
            # Greedy priced as the plan is: spills, reloads, recomputations,
            # and the callee-saved registers it gave values (not LR).
            gcost=g['price']
            if c['lower']>c['plan']: bad+=1
            rows.append((c['plan']-c['lower'],c['lower'],c['plan'],gcost,w,n))
            if gcost<=c['lower']: floor.append((c['lower'],gcost,w,n))
        print(f"  functions ok {len(rows)}; lower above plan in {bad}; sum lower {sum(x[1] for x in rows)/256:.1f} plan {sum(x[2] for x in rows)/256:.1f} greedy {sum(x[3] for x in rows)/256:.1f} (visits per entry)")
        rows.sort(key=lambda x:(-x[0],x[5]))
        print('  largest gaps (plan - lower), visits per entry: lower, plan, greedy')
        for gap,lo,pl,gc,w,n in rows[:12]: print(f"   {gap/256:9.1f}  {lo/256:9.1f} {pl/256:9.1f} {gc/256:9.1f}  {w:22} {n[:70]}")
        print(f'  functions where greedy costs less than our lower bound: {sum(1 for x in floor if x[1]<x[0])}, no more: {len(floor)}')
        # The allocation emitted, priced by the report, against greedy's in
        # the same order: the floor holds where it is never above.
        mine=sum(f['price'] for (vv,w,n),f in F.items() if vv==v); theirs=0; worse=[]
        for (vv,w,n),f in F.items():
            if vv!=v: continue
            g=F.get(((v[0],'greedy'),w,n))
            if not g: continue
            theirs+=g['price']
            if f['price']>g['price']: worse.append((f['price']-g['price'],w,n,B.get((w,n),{}).get('status')))
        print(f"  emitted, priced: {mine/256:.1f} against greedy {theirs/256:.1f}; above greedy in {len(worse)} functions, by {sum(x[0] for x in worse)/256:.1f}")
        for d,w,n,s in sorted(worse,reverse=True)[:8]: print(f"   +{d/256:.1f} {w:22} {n[:70]} {s}")
        floor.sort(key=lambda x:(-x[0],x[3]))
        for lo,gc,w,n in floor[:40]: print(f"   lower {lo/256:9.1f} greedy {gc/256:9.1f}  {w:22} {n[:80]}")
    print('\ncompile time (wall seconds, the study compiles with stats on and 4 jobs at once)')
    for v in VERSIONS:
        per={}
        for r in res:
            if (r['order'],r['alloc'])==v: per[r['file']]=r.get('elapsed',0.0)
        print(f"  {v[0]+'+'+v[1]:14} total {sum(per.values()):8.1f}  "+'  '.join(f"{w.split('/')[-1][:12]} {s:.1f}" for w,s in sorted(per.items())))


def by_function(F):
    # Weighted spills and reloads per function against greedy in the same
    # order: the largest excesses, and the four functions named in the
    # design, in visits per entry.
    for v in VERSIONS:
        if v[1]=='greedy' or (v[0],'greedy') not in VERSIONS: continue
        rows=[]
        for (vv,w,name),f in F.items():
            if vv!=v: continue
            g=F.get(((v[0],'greedy'),w,name))
            if not g: continue
            ds=(f['weighted_spills']-g['weighted_spills'])/256; dr=(f['weighted_reloads']-g['weighted_reloads'])/256
            rows.append((ds+dr,ds,dr,w,name,f,g))
        rows.sort(key=lambda x:(-x[0],x[4]))
        print(f'\nby function, {v[0]}+{v[1]} against {v[0]}+greedy, weighted spills and reloads (visits per entry)')
        print(f"  excess total {sum(x[0] for x in rows if x[0]>0):.1f} in {sum(1 for x in rows if x[0]>0)} functions; saving total {-sum(x[0] for x in rows if x[0]<0):.1f} in {sum(1 for x in rows if x[0]<0)}")
        shown=rows[:25]+[x for x in rows if any(n in x[4] for n in NAMED) and x not in rows[:12]]
        for d,ds,dr,w,name,f,g in shown:
            print(f"  {d:+10.1f}  spills {f['weighted_spills']/256:9.1f} vs {g['weighted_spills']/256:9.1f}  reloads {f['weighted_reloads']/256:9.1f} vs {g['weighted_reloads']/256:9.1f}  {w:22} {name[:80]}")


def main():
    mode=sys.argv[1]
    if mode=='static':
        verify='--verify' in sys.argv
        prepare_prices(VERSIONS)
        jobs=[(w,o,a,verify) for w in WANT for o,a in VERSIONS]
        with ThreadPoolExecutor(4) as x: res=list(x.map(static,jobs))
        (OUT/f'static{TAG}.json').write_text(json.dumps(res))
        report_static(res)
    elif mode=='same':
        # Stock bytes and determinism: every file by stock Clang and by the
        # private one without any switch, and twice under each of the
        # versions given (default d with Priroda's allocator).
        picked=VERSIONS if PICK else [('d','own')]
        prepare_prices(picked)
        def compile_one(job):
            w,who,k=job
            obj=OUT/f"same-{w.replace('/','_')}-{who}-{k}.o"
            if who=='stock':
                c,d=command(w,obj,[]); c[0]=str(S/'bin/clang-23'); e=dict(clean)
            elif who=='private':
                c,d=command(w,obj,[]); e=dict(clean)
            else:
                o,a=who.split('+'); c,d=command(w,obj,[]); e=environment(o,a,False,obj.stem)
            subprocess.run(['nice',*c],cwd=d,env=e,check=True,capture_output=True)
            h=subprocess.check_output(['shasum','-a','256',obj],text=True).split()[0]; obj.unlink()
            return job,h
        jobs=[(w,who,k) for w in WANT for who,k in [('stock',0),('private',0)]+[(o+'+'+a,r) for o,a in picked for r in (0,1)]]
        with ThreadPoolExecutor(4) as x: got=dict(x.map(compile_one,jobs))
        stock_same=all(got[(w,'stock',0)]==got[(w,'private',0)] for w in WANT)
        print('private without switches gives stock bytes on all twelve:',stock_same)
        for o,a in picked:
            v=o+'+'+a
            print(f'{v}: two runs identical on all twelve:',all(got[(w,v,0)]==got[(w,v,1)] for w in WANT),
                  ' differs from stock on',sum(got[(w,v,0)]!=got[(w,'stock',0)] for w in WANT),'of 12')
    elif mode=='report':
        report_static(json.loads((OUT/f'static{TAG}.json').read_text()))
    elif mode=='time':
        rounds=int(sys.argv[2]) if len(sys.argv)>2 and '=' not in sys.argv[2] else 3
        jobs=[(w,o,a,k) for k in range(rounds) for w in WANT for o,a in VERSIONS]
        with ThreadPoolExecutor(2) as x: res=list(x.map(timed,jobs))
        (OUT/f'time{TAG}.json').write_text(json.dumps(res))
        med=lambda v:sorted(v)[len(v)//2]
        base=VERSIONS[0]
        for v in VERSIONS:
            ins=[med([r['instructions'] for r in res if (r['order'],r['alloc'])==v and r['file']==w]) for w in WANT]
            cyc=[med([r['cycles'] for r in res if (r['order'],r['alloc'])==v and r['file']==w]) for w in WANT]
            bi=[med([r['instructions'] for r in res if (r['order'],r['alloc'])==base and r['file']==w]) for w in WANT]
            bc=[med([r['cycles'] for r in res if (r['order'],r['alloc'])==base and r['file']==w]) for w in WANT]
            print(f"{v[0]+'+'+v[1]:18} compiler instructions {sum(ins)} ({pct(sum(ins),sum(bi)):+.2f}%)  cycles {sum(cyc)} ({pct(sum(cyc),sum(bc)):+.2f}%)")


if __name__=='__main__':
    main()
