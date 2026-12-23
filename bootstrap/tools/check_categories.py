"""Check the ordering of Instruments' exported array on a separate control."""
import os,json,subprocess,sys,tempfile
from pathlib import Path
from xml.etree import ElementTree as ET
import shutil,time
work=Path(sys.argv[1]).resolve()
temp=Path(subprocess.check_output(['getconf','DARWIN_USER_TEMP_DIR'],text=True).strip())
if not all((work/k/'stop.json').exists() for k in ('v1','v2')):raise ValueError('build still running')
tool=work/'categories'
subprocess.run(['clang',Path(__file__).resolve().parents[1]/'tests/counters.s','-o',tool],check=True)
results={}
for key,description in [('a','independent adds'),('b','unpredictable branch'),('c','dependent division'),('d','jump stream')]:
    if shutil.disk_usage(temp).free<2300*1024**2:raise ValueError('temporary storage low')
    prior=set(temp.glob('instruments*.ktrace'))
    with tempfile.TemporaryDirectory(dir=work) as dest:
        trace=Path(dest)/'cal.trace'
        task=subprocess.Popen(['xcrun','xctrace','record','--template','CPU Counters','--time-limit','1800ms',
                   '--no-prompt','--output',trace,'--launch','--',tool,key],stdout=subprocess.DEVNULL)
        ours=set()
        while task.poll() is None:
            for f in set(temp.glob('instruments*.ktrace'))-prior-ours:
                ids=subprocess.run(['/usr/sbin/lsof','-t',str(f)],capture_output=True,text=True)
                if str(task.pid) in ids.stdout.split():ours.add(f)
            time.sleep(.35)
        if task.returncode:raise RuntimeError('trace failed')
        cmd=['xcrun','xctrace','export','--input',trace]
        meta=ET.fromstring(subprocess.check_output([*cmd,'--toc']))
        pid=int(meta.find('.//target/process').get('pid'))
        data=ET.fromstring(subprocess.check_output([*cmd,'--xpath','/trace-toc/run/data/table[@schema="CounterMetricByThread"]']))
        refs={e.get('id'):e for e in data.iter() if e.get('id')}
        def resolve(e):return refs[e.get('ref')] if 'ref' in e.attrib else e
        sums=[0,0,0,0]
        for row in data.iter('row'):
            proc=resolve(row[2])
            if proc.find('pid') is None or int(resolve(proc.find('pid')).text)!=pid:continue
            dur=int(resolve(row[1]).text)
            val=resolve(row[5]).text
            if not val: continue
            for i,x in enumerate(map(int,val.split())):sums[i]+=dur*x
        results[description]=[round(100*v/sum(sums),3) for v in sums]
        print(description,results[description],flush=True)
        for f in ours:
            if f.is_file() and not f.is_symlink() and subprocess.run(['/usr/sbin/lsof','-t',str(f)],capture_output=True).returncode==1:
                f.unlink()
(work/'categories.json').write_text(json.dumps(results,indent=2)+'\n')
