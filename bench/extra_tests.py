#!/usr/bin/env python3
"""Link the real BasicTests plus regression cases against one or more compatible archives."""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
from clang_blocks import link_args


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('build',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--also',type=Path,help='alternate implementation with identical headers')
    a=p.parse_args()
    build=a.build.resolve()
    out=a.out.resolve()
    out.mkdir(exist_ok=False)
    db=json.loads((build/'compile_commands.json').read_bytes())
    entry,=[e for e in db if e['file'].endswith('/unittests/Basic/DiagnosticTest.cpp')
            and 'BasicTests.dir' in e['output']]
    command=shlex.split(entry['command'])
    src=Path(__file__).resolve().with_name('diagnostic_cases.cpp')
    command[command.index(entry['file'])]=str(src)
    obj=out/'cases.o'
    command[command.index('-o')+1]=str(obj)
    with (out/'compile.log').open('w') as f:
        subprocess.run(command,cwd=entry['directory'],check=True,stderr=f,timeout=240)
    raw=subprocess.check_output(['ninja','-C',build,'-t','commands','BasicTests'],text=True)
    link=out/'link.txt'
    link.write_text(raw.strip().splitlines()[-1]+'\n')
    for variant in ('main','alternate') if a.also else ('main',):
        args=link_args(build,link)
        exe=out/variant
        args[args.index('-o')+1]=str(exe)
        args.insert(args.index('lib/libclangBasic.a'),str(obj))
        if variant=='alternate':
            args[args.index('lib/libclangBasic.a')]=str(a.also.resolve())
        with (out/(variant+'-link.log')).open('w') as log:
            subprocess.run(args,cwd=build,check=True,stderr=log,timeout=300)
        with (out/(variant+'-tests.log')).open('w') as log:
            subprocess.run([exe,'--gtest_color=no'],cwd=build,check=True,stdout=log,stderr=log,timeout=240)


if __name__=='__main__': main()
