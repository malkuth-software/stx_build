"""Check correspondence between profile indices, priced blocks and source data."""
from pathlib import Path
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[1]
IR=ROOT/'tests/flow.ll'


def run(cmd,**opts):
    return subprocess.run(cmd,capture_output=True,text=True,timeout=60,**opts)


def main(counter,extract,flow,engine):
    with tempfile.TemporaryDirectory() as d:
        path=Path(d)
        scan=path/'scan'
        scan.mkdir()
        out=path/'counted.bc'
        counter_run=run([counter,'12',IR,out],check=True)
        assert counter_run.stdout.split()==['12','7','12','0']
        assert run([counter,'12',IR,out]).returncode!=0
        assert run([counter,'wrong',IR,path/'bad.bc']).returncode!=0
        assert run([extract,out]).returncode==0
        tag=int.from_bytes(hashlib.sha256(IR.read_bytes()).digest()[:7],'big')+2
        if shutil.which('llvm-dis'):
            text=run(['llvm-dis',out,'-o','-'],check=True).stdout
            probes=[line for line in text.splitlines() if 'call void @llvm.instrprof.increment(' in line]
            assert len(probes)==12 and all(f'i64 {tag},' in row for row in probes)
        if not engine: return
        counts=path/'measured'
        counts.mkdir()
        original=run([extract,IR],check=True)
        (scan/'00012.jsonl').write_text(original.stdout)
        (scan/'00012.bc').write_bytes(IR.read_bytes())
        (scan/'index.ndjson').write_text(json.dumps(dict(facts='00012.jsonl',file='flow.ll'))+'\n')
        frames=[]
        for name,values in [(0,[1]),(1,[1]),(3,[2,1,1,2]),(5,[1]),(6,[1,2,1])]:
            frames.append(f'stx.12.{name}\n# Func Hash:\n{tag}\n# Num Counters:\n{len(values)}\n# Counter Values:\n')
            frames.append(''.join(f'{v}\n' for v in values)+'\n')
        (counts/'unit.txt').write_text(''.join(frames))
        dest=path/'out'
        run([sys.executable,'-B',ROOT/'tools/stx-analysis','recursive',scan,counts,dest,
             '--arch','arm64','--stx-flow',flow,'--stx-hierarchy',engine,'--feedback'],check=True)
        for directory in (dest,dest/'guided'):
            summary=json.loads((directory/'summary.json').read_text())
            assert summary['static']['visits']==12 and summary['observed']==10
            assert summary['weighted']['visits']==13
            graph=json.loads((directory/'nested.json').read_text())
            one,=graph['samples']
            assert one['matched_calls']==3 and one['depth']==2
            assert one['expanded']==one['exclusive']
        assert summary['weighted']['guided_calls']==2
        assert summary['weighted']['before']==json.loads((dest/'summary.json').read_text())['weighted']['before']
        backed=path/'frames'
        run([sys.executable,'-B',ROOT/'tools/stx-analysis','recursive',scan,counts,backed,
             '--arch','x86_64','--stx-flow',flow,'--stx-hierarchy',engine,'--frames'],check=True)
        report=json.loads((backed/'summary.json').read_text())
        assert report['storage']=='save_across_calls'
        total=report['weighted']
        assert total.get('priced_frame_visits',0)+total.get('unpriced_frame_visits',0)==13
        (scan/'00012.bc').write_bytes(IR.read_bytes()+b'\n')
        stale=run([sys.executable,'-B',ROOT/'tools/stx-analysis','recursive',scan,counts,path/'stale',
                   '--arch','arm64','--stx-flow',flow,'--stx-hierarchy',engine])
        assert stale.returncode and 'different input' in stale.stderr and not (path/'stale').exists()
        print('counter naming, revision guard, duplicate protection, weighted composition and guidance passed')


if __name__=='__main__':
    if not __debug__: raise RuntimeError("test assertions disabled")
    main(*sys.argv[1:4],sys.argv[4] if len(sys.argv)>4 else None)
