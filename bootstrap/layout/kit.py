"""kit.py TREE [BUILT_AS] : reduce a finished build tree to clang-23's link inputs.

Saves clang-23's link command (from Ninja) as TREE/link.cmd, with the tree's build-time path
BUILT_AS (default TREE) rewritten to TREE, then deletes every file of TREE that the command does
not name. What is left: the archives, the driver objects, Info.plist, link.cmd and bin/clang-23."""
import os,shlex,subprocess,sys
from pathlib import Path
T=Path(sys.argv[1]).resolve(); built=sys.argv[2] if len(sys.argv)>2 else str(T)
words=subprocess.check_output(['ninja','-C',str(T),'-t','commands','bin/clang-23'],text=True).strip().splitlines()[-1]
words=words.removeprefix(': && ').removesuffix(' && :').replace(built+'/',str(T)+'/')
(T/'link.cmd').write_text(words+'\n')
keep={T/'link.cmd',T/'bin/clang-23'}
for w in shlex.split(words):
    for part in w.split(','):
        p=Path(part.strip('"'))
        p=p if p.is_absolute() else T/p
        if p.is_file() and p.is_relative_to(T): keep.add(p)
gone=0; kept=0
for root,dirs,files in os.walk(T,topdown=False):
    for f in files:
        p=Path(root)/f
        if p in keep: kept+=1
        else: p.unlink(); gone+=1
    for d in dirs:
        q=Path(root)/d
        if q.is_symlink(): q.unlink()
        elif not any(q.iterdir()): q.rmdir()
print('kept',kept,'files, deleted',gone)
