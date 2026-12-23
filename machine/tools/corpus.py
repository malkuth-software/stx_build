#!/usr/bin/env python3
"""Build matching target-specific Clang inputs from one trusted build.

Run on a macOS build worker. Supply a complete, reviewed Clang 23 CMake
compilation database. Output is private and includes machine paths.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess

UNITS=(
    'Basic/Diagnostic.cpp','Basic/SourceManager.cpp','Lex/TokenLexer.cpp',
    'AST/ASTConsumer.cpp','Basic/FileManager.cpp','Basic/IdentifierTable.cpp',
    'Lex/Lexer.cpp','Parse/ParseAST.cpp','Parse/ParseStmt.cpp','AST/Decl.cpp',
    'Sema/SemaLookup.cpp','CodeGen/CodeGenAction.cpp','Serialization/ASTWriter.cpp',
)
ARCHES=('arm64','x86_64')


def digest(path):
    with path.open('rb') as f: return hashlib.file_digest(f,'sha256').hexdigest()


def flags(entry,arch):
    words=shlex.split(entry['command'])
    items=[]
    i=1
    while i<len(words):
        token=words[i]
        if token in ('-o','-MF','-MT','-MQ','-arch'):
            i+=2
            continue
        if token in ('-c','-MD','-MMD','-MP','-g','-gsplit-dwarf','-fdiagnostics-color','-Winvalid-pch'):
            i+=1
            continue
        if token=='-Xclang' and words[i+1] in ('-include-pch','-include'):
            if words[i+2]!='-Xclang' or 'cmake_pch' not in words[i+3]: raise ValueError('review PCH flags')
            i+=4
            continue
        if token in ('-load','-plugin','-add-plugin','-ivfsoverlay') or token.startswith(('@','-fplugin')):
            raise ValueError('review nonstandard compile action')
        items.append(token)
        i+=1
    return [*items,'-arch',arch,'-gline-tables-only','-c','-emit-llvm']


def prepare(a):
    build=a.build.resolve(strict=True)
    out=a.out.resolve()
    out.mkdir(parents=True,exist_ok=a.resume)
    db=json.loads((build/'compile_commands.json').read_bytes())
    tool=build/'bin/clang-23'
    resource=build/'lib/clang/23'
    if not resource.is_dir(): raise ValueError('incomplete Clang build')
    original=dict(build=str(build),compiler=digest(tool),source_db=digest(build/'compile_commands.json'))
    identity=out/'source.json'
    if identity.is_file():
        if json.loads(identity.read_text())!=original: raise ValueError('different input tree')
    else:
        identity.write_text(json.dumps(original,indent=2))
    records=[]
    for k,unit in enumerate(UNITS):
        row,=[r for r in db if r['file'].endswith('/clang/lib/'+unit)]
        for arch in ARCHES:
            stem=f'{k:02}-{arch}'
            target=out/(stem+'.bc')
            argv=[tool,'-resource-dir',resource,*flags(row,arch),'-o',target]
            if not target.is_file():
                if shutil.disk_usage(out).free<4<<30: raise OSError('insufficient scratch space')
                with (out/(stem+'.log')).open('w') as log:
                    result=subprocess.run(argv,check=False,cwd=build,timeout=600,stdout=log,stderr=log)
                if result.returncode: raise RuntimeError('failed '+stem)
            records.append(dict(arch=arch,source=unit,file=target.name,digest=digest(target)))
            print(stem,unit,target.stat().st_size,flush=True)
    (out/'index.json').write_text(json.dumps(records,indent=2)+'\n')


def cg(tool,unit,root,target,verify=True):
    arch=unit['arch']
    result=[tool,'-arch',arch,'-O3','-c','-x','ir','-Xclang','-disable-llvm-passes',
            '-fno-color-diagnostics',root/unit['file'],'-o',target]
    if verify: result+=['-mllvm','-verify-machineinstrs']
    return result


def env(mode,arch):
    return dict(os.environ,STX_MACHINE=mode,STX_LINE_BYTES='128' if arch=='arm64' else '64')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('build',type=Path)
    p.add_argument('out',type=Path)
    p.add_argument('--resume',action='store_true')
    prepare(p.parse_args())
