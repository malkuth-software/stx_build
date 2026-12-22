"""Inspect installed-style decisions without compiling a workload."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'bench/shuffle'))
from summarize import parse

CLI=Path(sys.argv[1]).resolve()
STUDY=Path(sys.argv[2]).resolve()


def run(*args,ok=True):
    record=subprocess.run(args,text=True,capture_output=True,timeout=60)
    if (record.returncode==0)!=ok: raise RuntimeError((args,record.stderr))
    return record.stdout


def tests(base):
    fixture=ROOT/'examples/shuffleboard'
    for arch,expected in (('arm64',36),('x86_64',35)):
        row=json.loads(run(CLI,arch,fixture/'shuffled.flow'))
        assert row['candidate']['finish']==expected
        assert row['candidate']['peak']==[5,0,0]
        assert sorted(row['candidate_order'])==list(range(19))
        assert not row['semantic_permission'] and row['selection']=='candidate'
        assert row['comparison']==('improved' if arch=='arm64' else 'restores_budget')
        assert json.loads(run(CLI,arch,fixture/'reference.flow'))['selection']=='input'
        other=json.loads(run(CLI,arch,fixture/'shuffled.flow','longest'))
        assert other['candidate']['peak']==[6,0,0]
    run(CLI,'amd64',fixture/'shuffled.flow',ok=False)
    run(CLI,'arm64',fixture/'shuffled.flow','unsupported',ok=False)
    run(CLI,'arm64',ROOT/'examples/anchors.flow',ok=False)
    branch=base/'terminal.flow'
    branch.write_text('stx.flow.1\nbody exit 1 ordered - i\nbranch - 1 0\nend\n')
    assert json.loads(run(CLI,'arm64',branch))['status']=='refused'
    blocked=base/'blocked.flow'
    blocked.write_text('stx.flow.1\nbody all 1 ordered i iiiiiii\ncompute i 1 0 1 2 3 4 5 6\nend 7\n')
    assert json.loads(run(CLI,'x86_64',blocked))['selection']=='unresolved'
    sample=base/'study.csv'
    sample.write_text(run(STUDY,'certified','200','11799','all'))
    report=parse(sample)['certified']
    assert report['graphs']==200
    assert all(len(rules['slack']['by_size'])==20 for rules in report['results'].values())
    run(STUDY,'open','151','0','sample',ok=False)
    run(STUDY,'open','2000200','0','sample',ok=False)


if __name__=='__main__':
    if not __debug__: raise RuntimeError("test assertions disabled")
    with tempfile.TemporaryDirectory() as name: tests(Path(name))
