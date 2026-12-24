"""Check the hierarchy CLI and reload its selected schedule with the original encoder."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

HIERARCHY,ENGINE=map(Path,sys.argv[1:])
MODULE=Path(__file__).resolve().parents[1]/'examples/nested.flow'


def run(*args,stdin=None,success=True):
    p=subprocess.run(args,input=stdin,text=True,capture_output=True,timeout=30)
    if (p.returncode==0)!=success:
        raise RuntimeError((args,p.returncode,p.stderr))
    if success: return [json.loads(line) for line in p.stdout.splitlines()]


def check(folder,arch,total):
    output=folder/(arch+'.dna')
    args=[HIERARCHY,arch,MODULE,'--verify']
    result=run(*args,'--save',output)
    assert len(result)==5
    assert all(x['verified'] and not x['semantic_permission'] for x in result)
    assert result[4]['after']==total and result[4]['joint_certified']
    assert result[1]['order'].index(1)==result[1]['bindings'][0][0]
    assert result==run(*args)
    # The stall level is asked for by name. It starts from the same bodies,
    # never ends worse, and hands up a cost whose lower end is the price.
    deeper=run(*args,'--strands')
    assert all('stalls' not in x and 'cost' not in x for x in result)
    for shallow,deep in zip(result,deeper):
        assert deep['verified'] and deep['before']==shallow['before'] and deep['after']<=shallow['after']
        assert deep['cost']==[deep['after'],deep['after']]
    assert [result[4]]==run(*args,'--body','4')
    priced,=run(*args,'--body','4','--frames')
    assert priced['frames_after']['complete'] and priced['frames_after']['pairs']==[0,0]
    data=output.read_bytes()
    run(*args,'--save',output,success=False)
    assert output.read_bytes()==data
    fresh=run(ENGINE,'inspect',output)
    assert [r['finish'] for r in fresh]==[r['after'] for r in result]
    assert [r['invocations'] for r in fresh]==[r['invocations'] for r in result]
    # The leaf is visited twice under each of the two parent invocations.
    changed,=run(ENGINE,'query',output,'4','extend','0','3','7')
    assert changed['visits']==4 and changed['after']==total+28
    for bad in ('5','4294967295','7.5','-1','4x'):
        run(*args,'--body',bad,success=False)
    run(*args,'--guide',stdin='1 1 80\n',success=False)
    opaque=folder/(arch+'.flow')
    opaque.write_text('stx.flow.1\nbody open 1 ordered i i\nexternal i 2 0\nend 1\n')
    cmd=[HIERARCHY,arch,opaque,'--verify','--guide']
    case,=run(*cmd,stdin='0 0 3000\n')
    assert case['guided']==1 and case['opaque']==1
    assert case['before']==case['after']==2 and not case['finish_certified']
    opaque_row,=run(*cmd,'--frames',stdin='')
    assert opaque_row['frames_before']['pairs'] is None
    assert not opaque_row['frames_after']['complete']
    wide=folder/(arch+'-wide.flow')
    wide.write_text('stx.flow.1\nbody wide 1 ordered i iiiiiiiii\ncompute i 1 0 1 2 3 4 5 6 7 8\nend 9\n')
    wide_row,=run(HIERARCHY,arch,wide,'--verify','--frames')
    assert not wide_row['frames_after']['complete'] and not wide_row['fits_known']
    for bad in ('0 0 0\n','0 0 3\n0 0 4\n','0 0 1','0 1 1\n','5 0 1\n','0 0 999999999\n'):
        run(*cmd,stdin=bad,success=False)


if not __debug__: raise RuntimeError('assertions disabled')
with tempfile.TemporaryDirectory() as root:
    check(Path(root),'arm64',103)
    check(Path(root),'x86_64',101)
