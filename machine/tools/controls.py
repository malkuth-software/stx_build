"""Exercise the real scheduler with the bounded C++ controls on both targets.

Create verified Mach-O and Linux ELF objects on the Mac build worker.
Then run the native command with the matching objects on each test host.
"""
import argparse
import json
from pathlib import Path
import subprocess
from audit import compare,same_input
from collect import check
from corpus import env,digest

ROOT=Path(__file__).resolve().parents[1]
TARGETS={'arm64':['-arch','arm64'],'x86_64':['-arch','x86_64'],
         'linux':['--target=x86_64-unknown-linux-gnu']}
OBSERVE=('stock','off','masks','measure','detail','dry')
GUIDE=('trial','apply','defer','memo')
MODES=OBSERVE+GUIDE


def inspect(arch,records):
    baseline=records['detail']
    trial=records['trial']
    result=[]
    matched={}
    for b,t in zip(baseline,trial,strict=True):
        check(same_input(b,t),'projections differ')
        if 'details' not in b:
            result.append(dict(status=b['status'],instructions=b['n']))
            continue
        name=b['details']['function']
        matched.setdefault(name,[]).append(b)
        facts=b['facts']
        regs=[]
        for op in b['details']['ops']:
            if op['physical']:
                regs.append(dict(instruction=op['opcode'],operands=op['physical']))
        row=dict(kernel=name,status=b['status'],instructions=b['n'],
                 atomic=facts['atomic'],ordered=facts['ordered'],blocked=facts['unsafe'],
                 barriers=facts['barriers'],unbounded=facts['unknown'],
                 may=facts['may'],predicates=facts['branch_inputs'],
                 aliases=[r['query'] for r in b['details']['alias']])
        if name=='fixed_divide':
            row['registers']=regs
            if arch=='x86_64':
                names={o['name'] for op in regs if 'DIV' in op['instruction']
                       for o in op['operands'] if o['implicit']}
                check({'EAX','EDX'}<=names,'missing implicit divide pair')
                check(b['status']=='barrier','unmodeled effects')
        if name in ('atom','fence','opaque_asm','ordered_read'):
            check(b['status'] in ('barrier','ordered_memory') and t['reversed']==0,'crossed a barrier')
        if b['status']=='priced':
            row['screen']=b['screen']
            row['line_bytes']=b['line']
            row['actual_vs_stock']=compare(arch,b,b['actual'],t['actual'])
            row['nominal_proposal']=b['vs_llvm']['after']
            row['predicate_proposal']=b['vs_llvm']['predicate_after']
            row['changed']=b['actual']!=t['actual']
            if name=='choose_path':
                check(b['predicate'] and b['facts']['branch_inputs']==1,'lost conditional inputs')
                check(row['actual_vs_stock']['predicate_after']<row['actual_vs_stock']['predicate_before'],
                      'predicate did not advance')
        result.append(row)
    alias,=matched['maybe_alias']
    separate,=matched['disjoint']
    check(alias['facts']['may']==1 and separate['facts']['may']==0,'alias control')
    check(alias['details']['alias'][0]['query']=='may_alias','wrong alias class')
    for name in ('fixed_divide','choose_path','predicate_work','atom','fence','opaque_asm','ordered_read','guarded_load'):
        check(name in matched,'missing '+name)
    return result


def build(a):
    root=a.stock.resolve(strict=True)
    out=a.out
    out.mkdir(exist_ok=False,parents=True)
    report={}
    for key,target in TARGETS.items():
        arch='arm64' if key=='arm64' else 'x86_64'
        signatures={}
        records={}
        output=out/'kernel.o'
        for mode in MODES:
            tool=root/'bin/clang-23' if mode=='stock' else a.probe
            flags=[*target,'-std=c++20','-nostdinc++','-resource-dir',root/'lib/clang/23','-O3',
                   '-gline-tables-only','-ffreestanding','-mllvm','-verify-machineinstrs','-c',
                   ROOT/'tests/kernels.cpp','-o',output]
            p=subprocess.run([tool,*flags],env=env(mode,arch),capture_output=True,timeout=100)
            logs=p.stderr.splitlines()
            check(p.returncode==0 and all(x.startswith(b'PRIRODA ') for x in logs),p.stderr[-1024:])
            records[mode]=[json.loads(x[8:]) for x in logs]
            signatures[mode]=digest(output)
            if mode in ('stock','apply'):
                output.replace(out/(key+'-'+mode+'.o'))
        check(all(signatures[x]==signatures['stock'] for x in OBSERVE),'observed object changed')
        check(all(signatures[x]==signatures['apply'] for x in GUIDE),'instrumentation affected output')
        # Fail closed on a missing or invalid machine line measurement.
        invalid=env('detail',arch)
        invalid['STX_LINE_BYTES']='96'
        p=subprocess.run([a.probe,*flags],env=invalid,capture_output=True,timeout=100)
        check(p.returncode==0 and digest(output)==signatures['stock'],'invalid line changed output')
        inspected=[json.loads(x[8:]) for x in p.stderr.splitlines() if x.startswith(b'PRIRODA ')]
        memory=[b for b in inspected if b.get('facts',{}).get('reads')]
        check(memory and all('screen' not in b for b in memory),'invalid line accepted')
        report[key]=dict(observers_equal=True,quiet_equal=True,invalid_line_refused=True,
                         object_changed=signatures['stock']!=signatures['apply'],
                         windows=inspect(arch,records))
    (out/'controls.json').write_text(json.dumps(report,indent=2)+'\n')
    for key,r in report.items(): print(key,len(r['windows']),'regions, controls verified')


def native(a):
    results={}
    for mode in ('stock','apply'):
        binary=(a.out/(a.target+'-'+mode)).resolve()
        obj=binary.with_suffix('.o')
        subprocess.run([a.compiler,'-std=c++20','-O2',ROOT/'tests/native.cpp',obj,'-o',binary],
                       check=True,timeout=120)
        result=json.loads(subprocess.check_output([binary],timeout=60))
        check(result['cases']==result['passed']==1032768,'incomplete native test')
        results[mode]=result
    check(results['stock']==results['apply'],'native output mismatch')
    data=dict(target=a.target,results=results)
    (a.out/('native-'+a.target+'.json')).write_text(json.dumps(data,indent=2)+'\n')
    print(data)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    sub=p.add_subparsers(required=True)
    b=sub.add_parser('build')
    for param in ('stock','probe','out'): b.add_argument(param,type=Path)
    b.set_defaults(action=build)
    n=sub.add_parser('native')
    n.add_argument('target',choices=('arm64','linux'))
    n.add_argument('out',type=Path)
    n.add_argument('--compiler',default='clang++')
    n.set_defaults(action=native)
    args=p.parse_args()
    args.action(args)
