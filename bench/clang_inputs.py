#!/usr/bin/env python3
"""Generate the workload manifests from a reviewed macOS Clang build.

The paths in these manifests are local. Do not publish the generated files.
Pass --instrumented to profile only the eight selection jobs on a separate
counter build. Keep that binary outside either timing population.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from compiler_pairs import command
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from scan_build import arguments


SELECTION=(
    ('syntax','Lex/Lexer.cpp'),('syntax','AST/Decl.cpp'),
    ('syntax','Parse/ParseExpr.cpp'),('syntax','Sema/SemaLookup.cpp'),
    ('syntax','CodeGen/CGExpr.cpp'),('object','src/dispatch.cpp'),
    ('object','src/encoder.cpp'),('pch','include/stx_priroda/program.hpp'))
EVALUATION=(
    ('syntax','Basic/SourceManager.cpp'),('syntax','Lex/TokenLexer.cpp'),
    ('syntax','Parse/ParseDecl.cpp'),('syntax','AST/Expr.cpp'),('syntax','AST/Stmt.cpp'),
    ('syntax','Sema/SemaType.cpp'),('syntax','CodeGen/CodeGenAction.cpp'),
    ('syntax','Basic/FileManager.cpp'),('syntax','Basic/IdentifierTable.cpp'),
    ('syntax','AST/TypePrinter.cpp'),('object','src/program.cpp'),
    ('object','src/regions.cpp'),('object','src/expand.cpp'),('object','src/hierarchy.cpp'),
    ('pch','include/stx_priroda/encoder.hpp'),('pch','include/stx_priroda/dispatch.hpp'),
    ('object','Basic/IdentifierTable.cpp'),('object','AST/ASTConsumer.cpp'),
    ('object','Parse/ParseAST.cpp'),('object','Basic/Diagnostic.cpp'),
    ('object','Lex/PreprocessorLexer.cpp'))

# A second population reserved for the indexing experiment. No jobs
# from the first two lists. Compile Clang source through both front and
# back ends, and serialize headers using the same option bundle.
CONFIRMATION=(
    ('syntax','Parse/ParseStmt.cpp'),('syntax','Parse/ParseDeclCXX.cpp'),
    ('syntax','AST/Type.cpp'),('syntax','Sema/SemaExprCXX.cpp'),
    ('syntax','Sema/SemaOverload.cpp'),('syntax','CodeGen/CGCall.cpp'),
    ('syntax','Lex/PPMacroExpansion.cpp'),('syntax','Basic/Targets.cpp'),
    ('object','AST/AttrImpl.cpp'),('object','Basic/DiagnosticIDs.cpp'),
    ('object','Lex/TokenConcatenation.cpp'),('object','Basic/SourceLocation.cpp'),
    ('object','Lex/LiteralSupport.cpp'),('object','Parse/ParsePragma.cpp'),
    ('pch','include/stx_priroda/flow.hpp'),('pch','include/stx_priroda/hierarchy.hpp'))


def manifest(items,db,a):
    rows=[]
    headers=a.resources.absolute()
    for group,source in items:
        if source.startswith(('src/','include/')):
            file=a.priroda.absolute()/source
            flags=['-O2','-std=c++20','-DNDEBUG','-isysroot',str(a.sdk.absolute()),
                   '-nostdinc++','-isystem',str(a.libcxx.absolute()),'-I',
                   str(a.priroda.absolute()/'include'),'-Xclang','-fno-pch-timestamp',str(file)]
            cwd=str(headers.parents[2])
        else:
            key='/clang/lib/'+source
            matches=[r for r in db if r['file'].endswith(key)]
            if len(matches)!=1: raise ValueError(f'expected one record for {source}, got {len(matches)}')
            entry,=matches
            file=Path(entry['file'])
            flags=arguments(entry)
            cwd=entry['directory']
        if not file.is_file() or not Path(cwd).is_dir():
            raise ValueError('missing build or input '+source)
        flags=['-resource-dir',str(headers),*flags]
        if group=='syntax': flags+=['-fsyntax-only']
        elif group=='object': flags+=['-c','-o','@OUTPUT@']
        elif group=='pch': flags=['-x','c++-header',*flags,'-o','@OUTPUT@']
        else: raise ValueError('invalid workload')
        rows.append(dict(group=group,name=group+'-'+file.name,flags=flags,cwd=cwd))
    return rows


def profile(binary,jobs,directory):
    directory.mkdir()
    for i,job in enumerate(jobs):
        with tempfile.TemporaryDirectory(dir=directory) as temporary:
            tmp=Path(temporary)
            env=dict(os.environ,LLVM_PROFILE_FILE=str(tmp/'case-%p.profraw'))
            subprocess.run(command(job,binary,tmp/'out'),check=True,capture_output=True,
                           env=env,cwd=job['cwd'],timeout=500)
            raw=list(tmp.glob('*.profraw'))
            if not raw: raise RuntimeError('no counters for '+job['name'])
            subprocess.run(['llvm-profdata','merge','--text','-sparse',*raw,
                            '-o',tmp/'counts.txt'],check=True)
            (tmp/'counts.txt').replace(directory/f"{i}-{job['name']}.txt")
        print(i,job['name'],flush=True)


def run(a):
    db=json.loads(a.database.read_bytes())
    for folder in (a.resources,a.sdk,a.libcxx,a.priroda):
        if not folder.is_dir(): raise ValueError('missing directory '+str(folder))
    train=manifest(SELECTION,db,a)
    held=manifest(EVALUATION,db,a)
    confirm=manifest(CONFIRMATION,db,a)
    headers=[row for row in held+confirm if row['group']=='pch']
    out=a.output.resolve()
    out.mkdir(parents=True,exist_ok=False)
    for name,rows in (('train',train),('held',held),('confirm',confirm),('headers',headers)):
        (out/(name+'.json')).write_text(json.dumps(rows,indent=2)+'\n')
    if a.instrumented: profile(a.instrumented.resolve(strict=True),train,out/'profiles')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('database',type=Path)
    p.add_argument('output',type=Path)
    for option in ('resources','sdk','libcxx','priroda'):
        p.add_argument('--'+option,type=Path,required=True)
    p.add_argument('--instrumented',type=Path)
    run(p.parse_args())
