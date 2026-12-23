#!/usr/bin/env python3
"""Prepare a reversible diagnostic lookup experiment on LLVM 23.1.7.

Only writes a new directory with a Clang VFS overlay and a reviewable patch.
All Clang objects in an experiment must use the same overlay.
"""
import argparse
import difflib
import json
from pathlib import Path


def replace_once(text,needle,replacement):
    if text.count(needle)!=1: raise ValueError('unexpected Clang revision at '+needle[:76])
    return text.replace(needle,replacement,1)


def diagnostics(text):
    text=replace_once(text,'#include <map>','#include <atomic>\n#include <map>')
    text=replace_once(text,'      Files.clear();',
                      '''      RecentDiagnosticFile.store(nullptr, std::memory_order_relaxed);
      Files.clear();''')
    key='    mutable std::map<FileID, File> Files;'
    text=replace_once(text,key,key+'''

    // This observer is scoped to this map. Insertion keeps element addresses
    // stable. clear() revokes the observer before releasing the owner.
    // Only the file is cached. Its transitions can still change in place.
    using FileEntry = std::map<FileID, File>::value_type;
    mutable std::atomic<FileEntry *> RecentDiagnosticFile{nullptr};''')
    return text


def lookup(text,caller=False):
    key='  auto OnePastIt =\n      llvm::partition_point(StateTransitions,'
    text=replace_once(text,key,'''  if (!StateTransitions.empty() && StateTransitions.back().Offset <= Offset)
    return StateTransitions.back().State;

'''+key)
    if caller:
        key='  const File *F = getFile(SrcMgr, Decomp.first);'
        text=replace_once(text,key,'''  FileEntry *const Cached = RecentDiagnosticFile.load(std::memory_order_relaxed);
  const File *const F = Cached != nullptr && (*Cached).first == Decomp.first
                            ? &(*Cached).second
                            : getFile(SrcMgr, Decomp.first);''')
    else:
        key='  // Get or insert the File for this ID.\n'
        text=replace_once(text,key,'''  FileEntry *const Cached = RecentDiagnosticFile.load(std::memory_order_relaxed);
  if (Cached != nullptr && (*Cached).first == ID)
    return &(*Cached).second;

'''+key)
    key='  if (Range.first != Range.second)\n    return &Range.first->second;'
    text=replace_once(text,key,'''  if (Range.first != Range.second) {
    FileEntry *const Hit = &*Range.first;
    RecentDiagnosticFile.store(Hit, std::memory_order_relaxed);
    return &(*Hit).second;
  }''')
    return text


def source_manager(text):
    key='  FileIDAndOffset getDecomposedLoc(SourceLocation Loc) const {\n    FileID FID = getFileID(Loc);'
    return replace_once(text,key,'''  FileIDAndOffset getDecomposedLoc(SourceLocation Loc) const {
    // The local interval already contains the base offset needed here.
    // Misses, including lazy loaded entries, retain the ordinary lookup.
    const SourceLocation::UIntTy Offset = Loc.getOffset();
    if (Offset >= LastLookupStartOffset && Offset < LastLookupEndOffset) {
      const unsigned Relative = Offset - LastLookupStartOffset;
      return FileIDAndOffset(LastFileIDLookup, Relative);
    }
    const FileID FID = getFileIDSlow(Offset);''')


def caller_lookup(text):
    return lookup(text,caller=True)


def order(text,capacity):
    # Only the cache policy changes. Lookup on a miss may reach lazy file
    # loading. Never carry an entry reference across the include walk.
    text=replace_once(text,'  IncludedLocMap.clear();','''  IncludedLocMap.clear();
  IBTUCache.clear();''')
    start=text.index('  // This is a magic number for limiting the cache size.')
    end=text.index('\n}',start)
    body='''  // Admit new pairs after saturation. A hit at capacity keeps the
  // current entries. A miss begins a new generation in the same table.
  constexpr unsigned Capacity = @N@U;
  const IsBeforeInTUCacheKey Key(LFID, RFID);
  if (IBTUCache.size() >= Capacity) {
    const InBeforeInTUCache::iterator Hit = IBTUCache.find(Key);
    if (Hit != IBTUCache.end())
      return (*Hit).second;
    IBTUCache.clear();
  }
  const InBeforeInTUCache::iterator Slot =
      IBTUCache.try_emplace(Key, LFID, RFID).first;
  return (*Slot).second;'''
    text=text[:start]+body.replace('@N@',str(capacity))+text[end:]
    start=text.index('  // If we are comparing a source location with multiple locations')
    end=text.index('  // Okay, we missed in the cache',start)
    text=text[:start]+'''  const FileID LeftQuery = LOffs.first;
  const FileID RightQuery = ROffs.first;
  {
    const InBeforeInTUCacheEntry &Hit =
        getInBeforeInTUCache(LeftQuery, RightQuery);
    if (Hit.isCacheValid()) {
      const bool Before = Hit.getCachedResult(LOffs.second, ROffs.second);
      return std::make_pair(true, Before);
    }
  }

'''+text[end:]
    key='      IsBeforeInTUCache.setCommonLoc(LOffs.first, LOffs.second, ROffs.second,'
    return replace_once(text,key,'''      // The walk can load a file and cause another comparison.
      InBeforeInTUCacheEntry &IsBeforeInTUCache =
          getInBeforeInTUCache(LeftQuery, RightQuery);
'''+key)


def rolling(text):
    return order(text,300)


def deeper(text):
    return order(text,16384)


def mixed(text):
    text=replace_once(text,'#include <cstddef>','#include <cstddef>\n#include <cstdint>')
    text=replace_once(text,'  /// Associates a FileID with its "included/expanded in" decomposed', '''  // Inclusion queries can arrive in long runs of adjacent IDs, separated
  // by gaps for expansions. Spread the runs before the bucket mask. The
  // table still compares the complete FileID and stores the original key.
  struct IncludedLocInfo : llvm::DenseMapInfo<FileID> {
    static unsigned getHashValue(FileID FID) {
      const std::uint64_t ID = FID.getHashValue();
      const unsigned Bucket = llvm::DenseMapInfo<std::uint64_t>::getHashValue(ID);
      return Bucket;
    }
  };

  /// Associates a FileID with its "included/expanded in" decomposed''')
    return replace_once(text,'  mutable llvm::DenseMap<FileID, FileIDAndOffset> IncludedLocMap;',
        '  mutable llvm::DenseMap<FileID, FileIDAndOffset, IncludedLocInfo> IncludedLocMap;')


def indexed(text):
    return mixed(source_manager(text))


def create(root,output,variant):
    root=root.resolve(strict=True)
    output=output.resolve()
    edits={}
    if variant in ('combined','diagnostic','caller','rolling','deeper','indexed'):
        edits.update({'clang/include/clang/Basic/Diagnostic.h':diagnostics,
                      'clang/lib/Basic/Diagnostic.cpp':lookup if variant in ('combined','diagnostic') else caller_lookup})
    if variant in ('combined','location','caller','rolling','deeper'):
        edits['clang/include/clang/Basic/SourceManager.h']=source_manager
    if variant in ('rolling','deeper'):
        edits['clang/lib/Basic/SourceManager.cpp']=rolling if variant=='rolling' else deeper
    if variant in ('indexed','mixed'):
        edits['clang/include/clang/Basic/SourceManager.h']=indexed if variant=='indexed' else mixed
    overlay={'version':0,'use-external-names':False,'roots':[]}
    changes=[]
    for name,edit in edits.items():
        path=root/name
        before=path.read_text()
        after=edit(before)
        changes.append((name,before,after))
    output.mkdir(parents=True,exist_ok=False)
    with (output/'clang.patch').open('x') as diff:
        for name,before,after in changes:
            target=output/name
            target.parent.mkdir(parents=True,exist_ok=True)
            target.write_text(after)
            overlay['roots'].append({'type':'file','name':str(root/name),'external-contents':str(target)})
            diff.writelines(difflib.unified_diff(before.splitlines(True),after.splitlines(True),'a/'+name,'b/'+name))
    (output/'overlay.json').write_text(json.dumps(overlay,indent=2)+'\n')


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('source',type=Path)
    p.add_argument('destination',type=Path)
    p.add_argument('--variant',choices=('combined','location','diagnostic','caller','rolling','deeper',
                   'mixed','indexed'),default='combined')
    args=p.parse_args()
    create(args.source,args.destination,args.variant)
