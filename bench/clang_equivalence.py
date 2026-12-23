#!/usr/bin/env python3
"""Check diagnostics, includes, macros, bytewise artifacts and PCH interchange."""
from collections import Counter
import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def run(args):
    tools=[args.stock.absolute(),args.trial.absolute()]
    options=['-std=c++20','-Wextra','-Wunused-variable','-fno-color-diagnostics',
             '-fno-caret-diagnostics','-resource-dir',str(args.resources.resolve()),
             '-Xclang','-fno-pch-timestamp']
    counts=Counter()
    with tempfile.TemporaryDirectory() as d:
        root=Path(d)

        def invoke(i,flags,want,output=None):
            if output and (root/output).exists(): (root/output).unlink()
            p=subprocess.run([tools[i],*options,*flags],cwd=root,capture_output=True,timeout=90)
            if p.returncode!=want:
                raise ValueError((i,flags,p.returncode,p.stderr[:430]))
            result=(p.stdout,p.stderr,(root/output).read_bytes() if output else b'')
            return result

        def compare(group,cmd,want=0,output=None):
            left=invoke(0,cmd,want,output)
            right=invoke(1,cmd,want,output)
            if left!=right: raise ValueError(group+' mismatch')
            counts[group]+=1
            return left

        # Repeated enter, leave and source location queries across a much
        # larger file table than the single cached entry.
        for n in range(64):
            severity=('ignored','warning','error')[n%3]
            unit=f'''#pragma clang diagnostic push
#pragma clang diagnostic {severity} "-Wunused-variable"
inline void site_{n}() {{ int unused_{n}; }}
#pragma clang diagnostic pop
'''
            (root/f'site_{n}.hpp').write_text(unit)
        includes=''.join(f'#include "site_{n}.hpp"\n' for n in range(64))
        (root/'many.cpp').write_text(includes+'int main() { return 0; }\n')
        flags=['-fsyntax-only','-ferror-limit=0','many.cpp']
        _,diag,_=compare('transitions',flags,1)
        if diag.count(b' error:')!=21 or diag.count(b' warning:')!=21:
            raise ValueError('unexpected source severities '+str(diag[:260]))
        for number in range(9):
            body='#define USE(X) int X\n'
            for n in range(12):
                level=('ignored','warning','error')[(number+n)%3]
                body+=f'#line {n+3} "source{number}.hpp"\n'
                body+=f'#pragma clang diagnostic {level} "-Wunused-variable"\n'
                body+=f'void test{n}() {{ USE(local{n}); }}\n'
            (root/'macro.cpp').write_text(body)
            compare('macro_line_directive',['-fsyntax-only','-ferror-limit=0','macro.cpp'],1)
        for n in (1,3,7,16,33):
            for j in reversed(range(n)):
                edge=f'#include "level{j+1}.hpp"\n' if j+1<n else ''
                text='#pragma clang diagnostic push\n'
                text+='#pragma clang diagnostic ignored "-Wunused-variable"\n'
                text+=edge+f'inline void f{j}() {{ int v{j}; }}\n'
                text+='#pragma clang diagnostic pop\n'
                (root/f'level{j}.hpp').write_text(text)
            (root/'outer.cpp').write_text('#include "level0.hpp"\nvoid outer() { int unused; }\n')
            _,message,_=compare('nested_include',['-fsyntax-only','outer.cpp'])
            if message.count(b' warning:')!=1: raise ValueError('unexpected nested suppression')
        for n in (0,1,2,12,128):
            text='#define DEP(X) ((X) + 1)\n'
            text+='template<int N> struct Index { static constexpr int value=DEP(N); };\n'
            text+=''.join(f'constexpr int v{i} = Index<{i}>::value;\n' for i in range(n))
            text+='int score(int x) { return x+Index<17>::value; }\n'
            (root/'valid.cpp').write_text(text)
            compare('preprocessor',['-E','valid.cpp'])
            compare('object_bytes',['-O2','-c','valid.cpp','-o','output.o'],output='output.o')
        header='''#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
inline int read_header(int value) { int unused; return value; }
#pragma clang diagnostic pop
template<int N> struct Number { static constexpr int value=N; };
'''
        (root/'input.hpp').write_text(header)
        (root/'use.cpp').write_text('int f() { int unused; return read_header(Number<23>::value); }\n')
        pch=['-O2','-x','c++-header','input.hpp','-o','test.pch']
        _,_,ref=compare('pch_bytes',pch,output='test.pch')
        reference=None
        for writer in (0,1):
            _,_,encoded=invoke(writer,pch,0,'test.pch')
            if encoded!=ref: raise ValueError('unstable PCH')
            for reader in (0,1):
                flags=['-include-pch','test.pch','-O2','-c','use.cpp','-o','consumer.o']
                data=invoke(reader,flags,0,'consumer.o')
                if reference is None: reference=data
                if data!=reference or data[1].count(b' warning:')!=1: raise ValueError('cross-PCH mismatch')
                counts['pch_reader_writer']+=1
    with args.output.open('x') as target:
        json.dump(dict(cases=sum(counts.values()),passed=dict(counts)),target,indent=2)
        target.write('\n')
    print(counts)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for field in ('stock','trial','resources','output'):p.add_argument(field,type=Path)
    run(p.parse_args())
