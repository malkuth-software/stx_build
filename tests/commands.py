"""CLI protocol and safety regressions. No compiler is started here."""
from pathlib import Path
import csv
import io
import json
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[1]
CLI=Path(sys.argv[1]).resolve()


def run(*args,stdin=None,ok=True):
    result=subprocess.run([CLI,*args],input=stdin,capture_output=True,text=True,timeout=20)
    if (result.returncode==0)!=ok:
        raise RuntimeError((args,result.returncode,result.stderr))
    return result.stdout


def main(out):
    for i,arch in enumerate(('arm64','x86_64')):
        file=out/f'{i}.dna'
        changed=out/f'{i}-revision.dna'
        info=json.loads(run('encode',arch,ROOT/'examples/anchors.flow',file))
        assert info['bodies']==4 and info['bytes']==file.stat().st_size
        run('encode',arch,ROOT/'examples/revised.flow',changed)
        restored=[json.loads(s) for s in run('inspect',file).splitlines()]
        assert restored[-1]['finish']==57
        assert all(q['construction_visits']==0 for q in restored)
        assert all(r['local_wait']==sum(r[k] for k in ['drain_wait','memory_order_wait',
                       'control_wait','capacity_wait','operand_wait']) for r in restored)
        rows=list(csv.DictReader(io.StringIO(run('ticker',file,'2'))))
        assert rows[1]['wait_source']=='drain' and int(rows[1]['wait'])==8
        assert rows[3]['operand_source']=='2'
        series=list(csv.DictReader(io.StringIO(run('ticker',file,'all'))))
        assert len(series)==sum(r['sites'] for r in restored)
        assert [r for r in series if r['body']=='2']==[dict(r,body='2') for r in rows]
        assert rows[0]['recoverable']=='7'
        results=[json.loads(line) for line in run('query',file,'3',stdin=
             'move 2 1 0\nmove 2 1 5\nreplace 0 1\nretime 2 2 2\nlimits 2 1\n').splitlines()]
        # One load start per tick on Arm, two on x86. The helper is
        # unchanged and its caller executes twice under either contract.
        gain=14 if arch=='arm64' else 16
        assert results[0]['delta']==-gain and results[0]['visits']==2
        assert results[1]['status']=='refused'
        assert results[2]['after']==43 and results[3]['after']==45
        assert results[4]==dict(first_gap=0,last_gap=4)
        assert json.loads(run('revise',file,'3','0',changed,'0'))['after']==43
        run('encode',arch,ROOT/'examples/anchors.flow',file,ok=False)
        assert json.loads(run('query',file,'3','move','2','1','0'))['after']==57-gain
        run('query',file,'1','unknown','0','1',ok=False)
        run('query',file,'3',stdin='X'*1024,ok=False)
        bad=out/f'{i}.bad'
        bad.write_bytes(file.read_bytes()[:-1])
        run('inspect',bad,ok=False)
    assert json.loads(run('revise',out/'0.dna','3','0',out/'1-revision.dna','0'))['status']=='refused'
    source='stx.flow.1\nbody a 1 independent i i\nload i 8 0\nend 1\n'
    for n,broken in enumerate((source.replace('end 1',''),source.replace('load i','hidden i'),
                               source.replace('8 0','8 1'),source.replace('8 0','-1 0'),
                               source.replace('8 0','0 0'),source.replace('load','call').replace('8 0','8 @0 0'),
                               source.replace('load','lo\0ad'),source.replace('independent','unsure'))):
        run('encode','arm64','-',out/f'broken{n}',stdin=broken,ok=False)
    large=source.replace(' 1 independent',' 9223372036854775809 independent')
    for name in ['project','other']:
        run('encode','arm64','-',out/name,stdin=large)
    assert json.loads(run('revise',out/'project','0','0',out/'other','0'))['status']=='refused'
    print("query, revision, ticker, invalid input and cross-module checks passed")


if __name__=='__main__':
    if not __debug__: raise RuntimeError("test assertions disabled")
    with tempfile.TemporaryDirectory() as directory:
        main(Path(directory))
