#!/usr/bin/env python3
"""Compiler front for the workload build. Keeps the optimized bitcode.

Every version of the workload is generated from the same bitcode, so only
the back end and the shaping stages can differ. CXX_REAL names the compiler
and CXX_FLAGS the flags every call needs. With CXX_ONLY_BITCODE the object is
an empty stand-in: the libraries are never linked from this build, and
versions.py generates every object again.
"""
import os
import shlex
import subprocess
import sys

if 'SLOT_DIR' in os.environ and 'SLOT_HELD' not in os.environ:
    os.environ['SLOT_HELD']='1'
    os.execv(sys.executable,[sys.executable,'-B',os.path.join(os.path.dirname(os.path.abspath(__file__)),'slot.py'),
                             sys.executable,'-B',os.path.abspath(__file__),*sys.argv[1:]])
real=shlex.split(os.environ['CXX_REAL'])+shlex.split(os.environ['CXX_FLAGS'])
args=sys.argv[1:]
if '-c' not in args or '-o' not in args or not any(a.endswith(('.cpp','.cc','.cxx')) for a in args):
    sys.exit(subprocess.run([*real,*args]).returncode)
at=args.index('-o')
out=args[at+1]
front=[*args[:at],*args[at+2:]]
code=subprocess.run([*real,*front,'-emit-llvm','-o',out+'.bc']).returncode
if code: sys.exit(code)
back=[a for a in args if a in ('-O3','-O2','-ffunction-sections','-fdata-sections','-fno-exceptions')]
with open(out+'.flags','w') as f: f.write('\n'.join(back))
if 'CXX_ONLY_BITCODE' in os.environ:
    empty=['-x','assembler','/dev/null','-c','-o',out]
    sys.exit(subprocess.run([*real,*empty]).returncode)
sys.exit(subprocess.run([*real,*back,'-w','-Xclang','-disable-llvm-passes','-c',out+'.bc','-o',out]).returncode)
