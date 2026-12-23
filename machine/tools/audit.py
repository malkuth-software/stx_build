"""Independent, symbolic max-plus audit of paired LLVM decisions.

The live C++ bound uses two scalar replays per support. This offline check
instead retains the maximum constant for every distinct affine term, right
up to the two observables. It never generates candidate orders.
"""


def verify(row, order, all_edges=False):
    ops=row['details']['ops']
    if sorted(order)!=list(range(len(ops))) or len(ops)!=row['n']:
        raise ValueError('incomplete permutation')
    issued=0
    for i in order:
        node=ops[i]
        if node['site']!=i or node['strong'] & ~node['prior'] or node['wait'] & ~node['strong']:
            raise ValueError('inconsistent machine unit')
        if node['strong' if not all_edges else 'prior'] & ~issued:
            raise ValueError('lost predecessor')
        issued|=1<<i


def join(dst,src,delay=0):
    for term,value in src.items():
        dst[term]=max(dst.get(term,0),value+delay)


def bits(mask):
    while mask:
        b=mask&-mask
        yield b.bit_length()-1
        mask-=b


def symbolic(arch,row,order):
    verify(row,order)
    issue,memory={'arm64':(2,1),'x86_64':(4,2)}[arch]
    issued=[]
    memories=[]
    heavy=[]
    stores=[]
    end={}
    finish={0:0}
    predicate={0:0}
    for i in order:
        op=row['details']['ops'][i]
        kind=op['service']
        start={0:0}
        if issued:
            join(start,issued[-1])
        for parent in bits(op['wait']):
            join(start,end[parent])
        ports=[(issued,issue)]
        if kind in (1,2): ports.append((heavy,1))
        if kind in (3,4): ports.append((memories,memory))
        if kind==4: ports.append((stores,1))
        for port,slots in ports:
            if len(port)>=slots: join(start,port[-slots],1)
            port.append(start)
        lo,mid,hi=op['ticks']
        if not 0<lo<=mid<=hi: raise ValueError('unbounded transfer')
        if lo==hi:
            end[i]={term:v+lo for term,v in start.items()}
        else:
            end[i]={term|(1<<i):v for term,v in start.items()}
        if len(end[i])>4096: return None
        join(finish,end[i])
        if op['predicate']: join(predicate,end[i])
    return finish,predicate


def value(terms,costs):
    return max(v+sum(costs[i] for i in bits(mask)) for mask,v in terms.items())


def worst(a,b,lo,hi):
    # For each term in b maximize its difference with *all* terms in a.
    answer=None
    for mask,offset in b.items():
        delays=[large if mask&(1<<k) else small for k,(small,large) in enumerate(zip(lo,hi))]
        trial=offset+sum(delays[i] for i in bits(mask))-value(a,delays)
        if answer is None or trial>answer: answer=trial
    return answer


def compare(arch,row,before,after):
    orig=symbolic(arch,row,before)
    test=symbolic(arch,row,after)
    if orig is None or test is None: return dict(skip='audit_limit')
    lo,mid,hi=zip(*(o['ticks'] for o in row['details']['ops']))
    result={}
    for key,a,b in zip(('finish','predicate'),orig,test):
        prefix='predicate_' if key=='predicate' else ''
        result[prefix+'before']=value(a,mid)
        result[prefix+'after']=value(b,mid)
        result['worst_'+key]=worst(a,b,lo,hi)
        result['low_'+key]=value(b,lo)-value(a,lo)
        result['high_'+key]=value(b,hi)-value(a,hi)
    return result


def same_input(base,test):
    # Only compare equal projections. Aliasing diagnostic queries and
    # position-dependent pressure counters are not part of the projection.
    if any(base[k]!=test[k] for k in ('id','status','n')): return False
    if 'details' not in base: return 'details' not in test
    if 'details' not in test: return False
    if any(base[k]!=test[k] for k in ('predicate','line','target_line')): return False
    return all(base['details'].get(k)==test['details'].get(k) for k in ('exit','function','ops'))
