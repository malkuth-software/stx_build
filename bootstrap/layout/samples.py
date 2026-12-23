"""samples.py OUT.json RUNS name=path ... : compile each of FILES (env) RUNS times with every compiler,
alternating, one at a time, under macOS `sample` at 1 ms, and sum the samples whose top of stack is
each function. Every compiler runs through a symbolic link named clangsample-<name>, so `sample -wait` attaches to
it and to nothing else. Needs env LAYOUT_ROOT and LAYOUT_LAB as judge.py. Run it under the measure lock."""
import json,os,re,shlex,shutil,subprocess,sys,time,collections
from pathlib import Path
R=Path(os.environ['LAYOUT_ROOT']); L=Path(os.environ['LAYOUT_LAB']); S=L/'data/tier/stock'
out=Path(sys.argv[1]); runs=int(sys.argv[2]); comp=dict(a.split('=',1) for a in sys.argv[3:])
want=os.environ['FILES'].split()
db=json.loads((S/'compile_commands.json').read_text()); rows={w:[x for x in db if x['file'].endswith('/lib/'+w)][0] for w in want}
clean={k:v for k,v in os.environ.items() if not k.startswith(('STX_','CMAKE_'))}
work=R/'tmp/samples'; work.mkdir(parents=True,exist_ok=True)
exe={}
for n,p in comp.items():
    exe[n]=work/("clangsample-"+n); exe[n].unlink(missing_ok=True); exe[n].symlink_to(Path(p).resolve())
TOP=re.compile(r'^\s+(.+?)\s+\(in ([^)]+)\)\s+(?:\+\s*\d+\s+)?(?:\[[^\]]*\]\s+)?(\d+)\s*$')
def top_of_stack(text):
    part=text.split('Sort by top of stack, same collapsed (when >= 5):',1)
    if len(part)<2: return {}
    got={}
    for line in part[1].split('\n\n')[0].splitlines():
        m=TOP.match(line)
        if m: got[m.group(1)+'  ('+m.group(2)+')']=int(m.group(3))
    return got
total={(n,w):collections.Counter() for n in comp for w in want}; counted=collections.Counter()
for k in range(runs):
    for w in want:
        for n in (list(comp) if k%2==0 else list(comp)[::-1]):
            o=work/'out.o'; o.unlink(missing_ok=True); rep=work/'sample.txt'; rep.unlink(missing_ok=True)
            s=subprocess.Popen(['/usr/bin/sample',exe[n].name,'600','1','-wait','-mayDie','-file',str(rep)],
                               stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            time.sleep(0.5)
            c=shlex.split(rows[w]['command']); c[c.index('-o')+1]=str(o); c[0]=str(exe[n]); c[1:1]=['--driver-mode=g++','-resource-dir',str(S/'lib/clang/23')]
            subprocess.run(c,cwd=rows[w]['directory'],env=clean,check=True,capture_output=True)
            s.wait(timeout=600)
            got=top_of_stack(rep.read_text(errors='replace')) if rep.exists() else {}
            total[(n,w)].update(got); counted[(n,w)]+=1
            print(k,w,n,sum(got.values()),flush=True)
json.dump({'%s|%s'%key:dict(v) for key,v in total.items()}|{'runs':{'%s|%s'%key:v for key,v in counted.items()}},open(out,'w'))
