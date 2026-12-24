"""Code layout for one Clang binary, from recorded calls.

table MAP NM OUT          functions of __TEXT,__text from an ld64 link map, with their object and
                          whether the symbol is local (from `nm -m`)
match STOCK INSTR OUT     functions of the instrumented binary, matched to stock by (name, object):
                          the FUNCS file for `fetch segments`
edges STOCK INSTR OUT F.. call counts per (caller, callee) of stock functions, summed over the
                          recorder's .edges files, and entries per callee
order STOCK EDGES NAME    write NAME.order (ld64 -order_file) and NAME.ids for one rule
starts STOCK MAP OUT      start of each stock function in a linked binary's map, in stock id order
honoured STOCK IDS MAP    how much of the requested order the linker kept
remap STOCK EDGES TARGET OUT  the recorded calls on another binary's function table
coverage STOCK EDGES ORDER MAP  order-file lines present in a linked binary, and their share of entries
summary NAME...           far touches per order over eval/NAME.parts, against the first NAME

Rules (deterministic: ties go to the stock address):
  c3-CAP     call-chain clustering (Ottoni and Maher 2017): callees join the cluster of their
             heaviest caller while the cluster stays within CAP bytes; clusters by density
  density    executed functions by entries per byte, no clustering
  first      executed functions in the order of their first entry (temporal)
  loggap     recursive bisection of executed functions minimising the log-gap cost of
             co-executed pairs (idea 7), from the first-entry windows
Functions that never ran keep their stock order after the executed ones.
"""
import json,math,re,struct,subprocess,sys,collections
from pathlib import Path

BASE=0x100000000

def read_map(path):
    objects={}; syms=[]; text=None; mode=None
    for line in open(path,errors='replace'):
        if line.startswith('# Object files:'): mode='o'; continue
        if line.startswith('# Sections:'): mode='s'; continue
        if line.startswith('# Symbols:'): mode='y'; continue
        if line.startswith('# Dead Stripped'): break
        if line.startswith('#'): continue
        if mode=='o':
            m=re.match(r'\[\s*(\d+)\]\s+(.*)$',line.rstrip('\n'))
            if m: objects[int(m.group(1))]=m.group(2)
        elif mode=='s':
            p=line.split()
            if len(p)>=4 and p[2]=='__TEXT' and p[3]=='__text': text=(int(p[0],16),int(p[0],16)+int(p[1],16))
        elif mode=='y':
            p=line.rstrip('\n').split('\t')
            if len(p)<3: continue
            a=int(p[0],16); s=int(p[1],16)
            m=re.match(r'\[\s*(\d+)\]\s(.*)$',p[2])
            if not m or not (text[0]<=a<text[1]) or s==0: continue
            syms.append((a,s,int(m.group(1)),m.group(2)))
    return objects,syms,text

def local_names(nmfile):
    out=set()
    for line in open(nmfile,errors='replace'):
        if '(__TEXT,__text)' in line and 'non-external' in line and 'was a private external' not in line:
            out.add(line.split()[-1])
    return out

def table(a):
    objects,syms,text=read_map(a[0]); local=local_names(a[1])
    rows=[dict(id=i,name=n,addr=ad,size=s,obj=objects.get(o,''),local=n in local) for i,(ad,s,o,n) in enumerate(syms)]
    json.dump(dict(text=text,functions=rows),open(a[2],'w'))
    print(len(rows),'functions,',sum(r['local'] for r in rows),'local; text',hex(text[0]),hex(text[1]))

def load(path): return json.load(open(path))

def member(obj):
    m=re.search(r'\(([^()]*)\)$',obj)
    return m.group(1) if m else obj.split('/')[-1]

def key(r): return (r['name'],member(r['obj']))

def ordername(obj):
    # ld64 names a local symbol as libX.a(member.o):_sym, or object.o:_sym outside an archive
    return obj.split('/')[-1]

def match(a):
    st=load(a[0])['functions']; it=load(a[1])['functions']
    index=collections.defaultdict(list)
    for r in st: index[key(r)].append(r)
    byname=collections.defaultdict(list)
    for r in st: byname[r['name']].append(r)
    out=[]; hit=0; bytes_hit=0
    for r in it:
        c=index.get(key(r)) or []
        if len(c)!=1: c=[x for x in byname.get(r['name'],[])] if len(byname.get(r['name'],[]))==1 else []
        sid=c[0]['id'] if len(c)==1 else -1; ss=c[0]['size'] if len(c)==1 else 0
        hit+=sid>=0; bytes_hit+=r['size'] if sid>=0 else 0
        out.append((r['addr']-BASE,r['size'],sid,ss))
    out.sort()
    with open(a[2],'w') as f:
        for o in out: f.write('%d %d %d %d\n'%o)
    print('instrumented functions',len(it),'matched',hit,'bytes matched %.1f%%'%(100*bytes_hit/sum(r['size'] for r in it)))

def instr_index(instr):
    it=load(instr)['functions']; it.sort(key=lambda r:r['addr'])
    starts=[r['addr']-BASE for r in it]
    return it,starts

def edges(a):
    import bisect
    st=load(a[0])['functions']; it,starts=instr_index(a[1])
    smap={}
    sk=collections.defaultdict(list)
    for r in st: sk[key(r)].append(r['id'])
    sn=collections.defaultdict(list)
    for r in st: sn[r['name']].append(r['id'])
    for i,r in enumerate(it):
        c=sk.get(key(r)) or (sn.get(r['name']) if len(sn.get(r['name'],[]))==1 else [])
        smap[i]=c[0] if len(c)==1 else -1
    pair=collections.Counter(); entries=collections.Counter(); unknown=0; total=0
    for f in a[3:]:
        data=open(f,'rb').read()
        for callee,site,count in struct.iter_unpack('<IIQ',data):
            total+=count
            g=bisect.bisect_right(starts,callee)-1
            if g<0 or starts[g]!=callee or smap[g]<0: unknown+=count; continue
            c=bisect.bisect_right(starts,site)-1
            caller=smap[c] if c>=0 and site<starts[c]+it[c]['size'] else -1
            entries[smap[g]]+=count
            if caller>=0: pair[(caller,smap[g])]+=count
    json.dump(dict(entries=sorted(entries.items()),pairs=[[c,g,n] for (c,g),n in sorted(pair.items())],
                   calls=total,unmatched=unknown,files=len(a)-3),open(a[2],'w'))
    print('calls',total,'unmatched callee %.3f%%'%(100*unknown/max(total,1)),'functions entered',len(entries),'pairs',len(pair))

def firsts(stock,instr,files):
    """First-entry order per recorded process, as stock ids."""
    import bisect
    st=load(stock)['functions']; it,starts=instr_index(instr)
    sk=collections.defaultdict(list)
    for r in st: sk[key(r)].append(r['id'])
    out=[]
    for f in files:
        seq=[]
        for (callee,) in struct.iter_unpack('<I',open(f,'rb').read()):
            g=bisect.bisect_right(starts,callee)-1
            if g>=0 and starts[g]==callee:
                c=sk.get(key(it[g]))
                if c and len(c)==1: seq.append(c[0])
        out.append(seq)
    return out

def c3(st,ent,pairs,cap):
    size={r['id']:r['size'] for r in st}; addr={r['id']:r['addr'] for r in st}
    hot=sorted(ent,key=lambda f:(-ent[f],addr[f]))
    caller=collections.defaultdict(list)
    for c,g,n in pairs:
        if c!=g: caller[g].append((n,c))
    cl={f:[f] for f in hot}; of={f:f for f in hot}; csize={f:size[f] for f in hot}; cw={f:ent[f] for f in hot}
    for f in hot:
        if not caller[f]: continue
        n,c=max(caller[f],key=lambda x:(x[0],-addr[x[1]]))
        if c not in of: continue
        a,b=of[c],of[f]
        if a==b or csize[a]+csize[b]>cap: continue
        if n*10<ent[f]: continue           # the heaviest caller makes fewer than a tenth of the calls
        cl[a].extend(cl[b])
        for x in cl[b]: of[x]=a
        csize[a]+=csize[b]; cw[a]+=cw[b]; del cl[b]
    roots=sorted(cl,key=lambda r:(-cw[r]/max(csize[r],1),addr[cl[r][0]]))
    return [f for r in roots for f in cl[r]]

def loggap(st,windows,depth=18):
    """Balanced recursive bisection (Dhulipala et al. 2016) of executed functions. A 'document'
    is a window of 64 consecutive first entries of one process; the cost of a split counts, per
    document, the log-gap bits n*log2(m/(n+1)) of its functions on each side."""
    addr={r['id']:r['addr'] for r in st}
    docs=[]
    for seq in windows:
        for i in range(0,len(seq),64): docs.append(seq[i:i+64])
    fdocs=collections.defaultdict(list)
    for d,doc in enumerate(docs):
        for f in set(doc): fdocs[f].append(d)
    nodes=sorted(fdocs,key=lambda f:(min(fdocs[f]),addr[f]))
    def cost(n,m): return n*math.log2(m/(n+1))
    def split(items,level):
        if len(items)<=2 or level>=depth: return items
        half=len(items)//2; L=items[:half]; R=items[half:]
        for _ in range(12):
            cl=collections.Counter(); cr=collections.Counter()
            for f in L:
                for d in fdocs[f]: cl[d]+=1
            for f in R:
                for d in fdocs[f]: cr[d]+=1
            nl,nr=len(L),len(R)
            def gain(f,src,dst,ns,nd):
                g=0.0
                for d in fdocs[f]:
                    g+=cost(src[d],ns)+cost(dst[d],nd)-cost(src[d]-1,ns)-cost(dst[d]+1,nd)
                return g
            gl=sorted(((gain(f,cl,cr,nl,nr),addr[f],f) for f in L),reverse=True)
            gr=sorted(((gain(f,cr,cl,nr,nl),addr[f],f) for f in R),reverse=True)
            moved=0; sl=set(); sr=set()
            for (a,_,x),(b,_,y) in zip(gl,gr):
                if a+b<=0: break
                sl.add(x); sr.add(y); moved+=1
            if not moved: break
            L=[f for f in L if f not in sl]+sorted(sr,key=lambda f:addr[f]); R=[f for f in R if f not in sr]+sorted(sl,key=lambda f:addr[f])
        return split(L,level+1)+split(R,level+1)
    return split(nodes,0)

def order(a):
    st=load(a[0])['functions']; e=load(a[1]); name=a[2]; rule=Path(name).name
    ent={f:n for f,n in e['entries']}; pairs=e['pairs']
    if rule.startswith('c3-'): hot=c3(st,ent,pairs,int(rule[3:]))
    elif rule=='density':
        size={r['id']:r['size'] for r in st}; addr={r['id']:r['addr'] for r in st}
        hot=sorted(ent,key=lambda f:(-ent[f]/max(size[f],1),addr[f]))
    elif rule in ('first','loggap'):
        w=firsts(a[0],a[3],a[4:]); seen=set(); hot=[]
        if rule=='first':
            for seq in w:
                for f in seq:
                    if f not in seen: seen.add(f); hot.append(f)
        else: hot=loggap(st,w)
        hot+= [f for f in sorted(ent) if f not in set(hot)]
    else: raise SystemExit('unknown rule '+rule)
    byid={r['id']:r for r in st}
    with open(name+'.order','w') as f:
        for i in hot:
            r=byid[i]
            f.write((ordername(r['obj'])+':' if r['local'] else '')+r['name']+'\n')
    with open(name+'.ids','w') as f: f.write('\n'.join(map(str,hot))+'\n')
    print(rule,'executed functions placed',len(hot),'bytes',sum(byid[i]['size'] for i in hot))

def starts(a):
    st=load(a[0])['functions']; objects,syms,text=read_map(a[1])
    where={}
    for ad,s,o,n in syms: where.setdefault((n,member(objects.get(o,''))),ad)
    out=[]; miss=0
    for r in st:
        x=where.get(key(r))
        if x is None: miss+=1; x=r['addr']
        out.append(x)
    open(a[2],'w').write('\n'.join(map(str,out))+'\n')
    print('functions',len(st),'not found in map',miss)

def honoured(a):
    st=load(a[0])['functions']; ids=[int(x) for x in open(a[1]).read().split()]
    objects,syms,text=read_map(a[2])
    where={}
    for ad,s,o,n in syms: where.setdefault((n,member(objects.get(o,''))),ad)
    byid={r['id']:r for r in st}
    got=[where.get(key(byid[i])) for i in ids]
    found=[g for g in got if g is not None]
    inorder=sum(1 for x,y in zip(found,found[1:]) if y>x)
    span=sum(byid[i]['size'] for i in ids)
    front=sum(1 for g in found if g<text[0]+span+4*len(ids))
    print(json.dumps(dict(requested=len(ids),found=len(found),consecutive_in_order=inorder,
                          within_front=front,front_bytes=span)))

def remap(a):
    """remap STOCK EDGES TARGET OUT: the same recorded calls on another binary's functions (TARGET,
    a table from that binary's map), matched by (name, object); calls of unmatched functions drop."""
    st=load(a[0])['functions']; e=load(a[1]); tg=load(a[2])['functions']
    # A local symbol is matched by (name, object). A global one by name alone: of a weak
    # definition emitted in several objects the linker keeps one, not always from the same object.
    index=collections.defaultdict(list); names=collections.defaultdict(list)
    for r in tg:
        index[key(r)].append(r['id'])
        if not r['local']: names[r['name']].append(r['id'])
    to={}
    for r in st:
        c=index.get(key(r),[]) if r['local'] else names.get(r['name'],[])
        if len(c)==1: to[r['id']]=c[0]
    ent=collections.Counter(); pair=collections.Counter(); lost=0
    for f,n in e['entries']:
        if f in to: ent[to[f]]+=n
        else: lost+=n
    for c,g,n in e['pairs']:
        if c in to and g in to: pair[(to[c],to[g])]+=n
    json.dump(dict(entries=sorted(ent.items()),pairs=[[c,g,n] for (c,g),n in sorted(pair.items())],
                   calls=e['calls'],unmatched=e.get('unmatched',0),remapped_from=a[0]),open(a[3],'w'))
    print('entries kept %.4f%%'%(100-100*lost/max(1,sum(n for _,n in e['entries']))),'functions',len(ent),'pairs',len(pair))

def coverage(a):
    """coverage STOCK EDGES ORDER MAP: how many order-file lines name a function of MAP's binary,
    and the share of recorded entries (stock's call counts) they carry."""
    st=load(a[0])['functions']; e=load(a[1]); lines=open(a[2]).read().split('\n')
    objects,syms,text=read_map(a[3])
    have={(n,objects.get(o,'').split('/')[-1]) for _,_,o,n in syms}; names={n for _,_,_,n in syms}
    def present(line):
        if ':' in line and '(' in line.split(':',1)[0]+')':
            obj,n=line.split(':',1)
            return (n,obj) in have
        return line in names
    want=[l for l in lines if l]; found=sum(present(l) for l in want)
    byid={r['id']:r for r in st}; ent=dict((f,n) for f,n in e['entries']); tot=sum(ent.values())
    got=0
    for f,n in ent.items():
        r=byid[f]; line=(ordername(r['obj'])+':' if r['local'] else '')+r['name']
        got+=n if present(line) else 0
    print(json.dumps(dict(lines=len(want),found=found,entries_share=round(got/tot,6))))

COLUMNS=[('64','768','A72 L1I 48K'),('64','a72_l1i_3way','A72 L1I 3-way'),('64','16384','A72 L2 1M'),
         ('128','1024','M4 E L1I 128K'),('128','1536','M4 P L1I 192K'),('4096','48','4K pages, 48'),('16384','32','16K pages, 32')]

def read_parts(path):
    return json.loads('{'+open(path).read().rstrip().rstrip(',')+'}')

def far(part,g,c):
    x=part[g]
    return x[c] if c in x else x['far'][c]

def summary(a):
    names=a; parts={n:read_parts('eval/%s.parts'%n) for n in names}; base=parts[names[0]]
    print('%-12s'%'order'+''.join('%16s'%c[2] for c in COLUMNS))
    for n in names:
        row=[]
        for g,c,_ in COLUMNS:
            v=sum(far(parts[n][f],g,c) for f in parts[n]); b=sum(far(base[f],g,c) for f in base)
            row.append('%+15.2f%%'%(100*(v/b-1)) if n!=names[0] else '%16d'%v)
        print('%-12s'%n+''.join(row))
    worst={}
    for n in names[1:]:
        for g,c,lab in COLUMNS:
            per=[100*(far(parts[n][f],g,c)/far(base[f],g,c)-1) for f in base if far(base[f],g,c)]
            worst[(n,lab)]=max(per)
    print('largest per-file rise against the first:')
    for n in names[1:]: print('%-12s'%n+''.join('%+15.2f%%'%worst[(n,lab)] for _,_,lab in COLUMNS))

if __name__=='__main__':
    cmd=sys.argv[1]; args=sys.argv[2:]
    dict(table=table,match=match,edges=edges,order=order,starts=starts,honoured=honoured,summary=summary,coverage=coverage,remap=remap)[cmd](args)
