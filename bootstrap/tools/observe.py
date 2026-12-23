"""Short private M4 CPU Counters windows. Discard unrelated rows and raw traces."""
import os,time,subprocess,json,shutil,sys
from pathlib import Path
from xml.etree import ElementTree as ET
from datetime import datetime,timezone
import tempfile

root=Path(sys.argv[1]).resolve()
temp=Path(subprocess.check_output(['getconf','DARWIN_USER_TEMP_DIR'],text=True).strip())


def processes(roots):
    rows={}
    for line in subprocess.check_output(['ps','-A','-c','-o','pid=,ppid=,comm='],text=True).splitlines():
        pieces=line.split(None,2)
        if len(pieces)==3: rows[int(pieces[0])]=(int(pieces[1]),pieces[2].strip('()'))
    result={}
    for pid,(parent,command) in rows.items():
        if command not in ('clang-23','clang++','clang'):continue
        n=pid
        while n in rows and n>1 and n not in roots:
            n=rows[n][0]
        if n in roots: result[pid]=roots[n]
    return result


def retain(data,owned,report):
    refs={}
    counts={}
    for row in ET.fromstring(data).iter('row'):
        report['rows']+=1
        for e in row.iter():
            if 'id' in e.attrib:
                refs[e.get('id')]=e
        def resolve(e):
            return refs[e.get('ref')] if 'ref' in e.attrib else e
        proc=resolve(row[2])
        if proc.find('pid') is None: continue
        pid=int(resolve(proc.find('pid')).text)
        if pid not in owned:continue
        report['matches']+=1
        core=resolve(row[4]).get('fmt','unknown')
        vals=resolve(row[5])
        if not vals.text: continue
        v=list(map(int,vals.text.split()))
        if len(v)!=4 or sum(v)==0:continue
        dur=int(resolve(row[1]).text)
        if dur<=0:continue
        key=str(pid)+'/'+core
        obj=counts.setdefault(key,dict(label=owned[pid],pid=pid,core=core,ns=0,samples=0,weighted=[0]*4))
        obj['ns']+=dur
        obj['samples']+=1
        for i in range(4):obj['weighted'][i]+=v[i]*dur
    return list(counts.values())


def capture(owners):
    if shutil.disk_usage(temp).free<2400*1024**2 or shutil.disk_usage(root).free<4*2**30:
        return dict(error='low space')
    owned=processes(owners)
    prior=set(temp.glob('instruments*.ktrace'))
    ours=set()
    with tempfile.TemporaryDirectory(dir=root) as folder:
        output=Path(folder)/'pair.trace'
        try:
            p=subprocess.Popen(['xcrun','xctrace','record','--template','CPU Counters','--time-limit','1550ms',
                 '--window','1300ms','--no-prompt','--all-processes','--output',output],
                 stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            start=time.monotonic()
            while p.poll() is None:
                owned.update(processes(owners))
                if not ours:
                    for f in set(temp.glob('instruments*.ktrace'))-prior:
                        out=subprocess.run(['/usr/sbin/lsof','-t',str(f)],capture_output=True,text=True)
                        if str(p.pid) in out.stdout.split():ours.add(f)
                if time.monotonic()-start>160 or shutil.disk_usage(temp).free<1500*1024**2:
                    p.terminate()
                    p.wait(timeout=20)
                    return dict(error='capture limit')
                time.sleep(.25)
            if p.returncode:return dict(error='recorder')
            args=['xcrun','xctrace','export','--input',output]
            meta=subprocess.check_output([*args,'--toc'],stderr=subprocess.DEVNULL,timeout=110)
            record=ET.fromstring(meta)
            desc=next(t.get('swift-table','') for t in record.iter('table') if t.get('schema')=='CounterMetricByThread')
            if 'Instruction Delivery Bottleneck' not in desc: return dict(error='schema')
            data=subprocess.check_output([*args,'--xpath','/trace-toc/run/data/table[@schema="CounterMetricByThread"]'],
                                         stderr=subprocess.DEVNULL,timeout=130)
            known={int(p.get('pid')) for p in record.iter('process') if p.get('pid','').isdigit()}
            report=dict(start=record.findtext('.//start-date'),end=record.findtext('.//end-date'),
                        pids=len(owned),ids_in_trace=len(known.intersection(owned)),rows=0,matches=0)
            report['records']=retain(data,owned,report)
            return report
        finally:
            for f in ours:
                if not f.exists() or f.is_symlink() or f.stat().st_uid!=os.getuid():continue
                if subprocess.run(['/usr/sbin/lsof','-t',str(f)],capture_output=True).returncode==1:
                    f.unlink()


os.umask(0o077)
info=json.loads((root/'started.json').read_bytes())
roots={pid:label for label,pid in info['pids'].items()}
with (root/'windows.jsonl').open('a') as log:
    while not any((root/d/'stop.json').exists() for d in ('v1','v2')):
        t=time.monotonic()
        try: row=capture(roots)
        except Exception as e: row={'error':type(e).__name__}
        print(json.dumps(row),file=log,flush=True)
        print(datetime.now(timezone.utc).isoformat(timespec='seconds'),row.get('error','ok'),
              len(row.get('records',[])),row.get('rows'),row.get('pids'),row.get('ids_in_trace'),row.get('matches'),shutil.disk_usage(temp).free//2**20,flush=True)
        if row.get('error'):break
        if '--once' in sys.argv:break
        while time.monotonic()-t<65 and not any((root/d/'stop.json').exists() for d in ('v1','v2')):time.sleep(1)
