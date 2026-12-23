// Additional regression cases for a Clang 23 BasicTests executable.
// This test translation unit is separate from the measured compiler.
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticSema.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/Support/MemoryBuffer.h"
#include "gtest/gtest.h"
#include <array>
#include <memory>
#include <utility>

namespace {
using namespace clang;

struct Environment {
    DiagnosticOptions options{};
    DiagnosticsEngine diag{DiagnosticIDs::create(),options};
    FileSystemOptions files{};
    FileManager manager{files};
    SourceManager source{diag,manager};
    Environment() { diag.setSourceManager(&source); }
    ~Environment() { diag.setSourceManager(nullptr); }
    [[nodiscard]] FileID add(const llvm::StringRef name) {
        std::unique_ptr<llvm::MemoryBuffer> buffer=llvm::MemoryBuffer::getMemBufferCopy("abcdefghijklmnop",name);
        const FileID id=source.createFileID(std::move(buffer));
        return id;
    }
};

TEST(PrirodaDiagnostics, CachedFileStillUsesTheQueriedOffset) {
    Environment env{};
    const FileID id=env.add("offset.cpp");
    env.source.setMainFileID(id);
    const SourceLocation start=env.source.getLocForStartOfFile(id);
    constexpr diag::kind warning=diag::warn_unused_function;
    env.diag.setSeverity(warning,diag::Severity::Warning,{});
    env.diag.setSeverity(warning,diag::Severity::Ignored,start.getLocWithOffset(2));
    env.diag.setSeverity(warning,diag::Severity::Warning,start.getLocWithOffset(6));
    env.diag.setSeverity(warning,diag::Severity::Ignored,start.getLocWithOffset(9));
    for (const int i : {1,2,3,5,6,7,9,10,16,14,6,4,2,0,12,7,1}) {
        const bool ignore=(i>=2 && i<6) || i>=9;
        EXPECT_EQ(env.diag.isIgnored(warning,start.getLocWithOffset(i)),ignore);
    }
}

TEST(PrirodaDiagnostics, InvalidationAcrossFileTableResets) {
    Environment env{};
    const FileID first=env.add("a.cpp");
    env.source.setMainFileID(first);
    const FileID second=env.add("b.cpp");
    const SourceLocation a=env.source.getLocForStartOfFile(first);
    const SourceLocation b=env.source.getLocForStartOfFile(second);
    constexpr diag::kind warning=diag::warn_unused_function;
    env.diag.setSeverity(warning,diag::Severity::Warning,{});
    env.diag.setSeverity(warning,diag::Severity::Ignored,a.getLocWithOffset(1));
    EXPECT_TRUE(env.diag.isIgnored(warning,a.getLocWithOffset(3)));
    EXPECT_TRUE(env.diag.isIgnored(warning,a.getLocWithOffset(4)));
    env.diag.ResetPragmas();
    env.diag.setSeverity(warning,diag::Severity::Warning,b.getLocWithOffset(3));
    EXPECT_FALSE(env.diag.isIgnored(warning,a.getLocWithOffset(4)));
    env.diag.setSeverity(warning,diag::Severity::Ignored,b.getLocWithOffset(6));
    EXPECT_TRUE(env.diag.isIgnored(warning,b.getLocWithOffset(8)));
    env.diag.Reset();
    env.diag.setSeverity(warning,diag::Severity::Warning,{});
    env.diag.setSeverity(warning,diag::Severity::Ignored,a.getLocWithOffset(2));
    // A second top-level file inherits the current state of the shared
    // imaginary root at its first lookup. Set that state explicitly.
    env.diag.setSeverity(warning,diag::Severity::Warning,a.getLocWithOffset(5));
    EXPECT_FALSE(env.diag.isIgnored(warning,b.getLocWithOffset(8)));
    EXPECT_TRUE(env.diag.isIgnored(warning,a.getLocWithOffset(3)));
    EXPECT_FALSE(env.diag.isIgnored(warning,a.getLocWithOffset(7)));
}

TEST(PrirodaDiagnostics, TopLevelFilesShareTheRootState) {
    Environment env{};
    const FileID first=env.add("left.cpp");
    env.source.setMainFileID(first);
    const FileID second=env.add("right.cpp");
    const SourceLocation a=env.source.getLocForStartOfFile(first);
    const SourceLocation b=env.source.getLocForStartOfFile(second);
    constexpr diag::kind warning=diag::warn_unused_function;
    env.diag.setSeverity(warning,diag::Severity::Warning,{});
    env.diag.setSeverity(warning,diag::Severity::Ignored,a.getLocWithOffset(1));
    EXPECT_TRUE(env.diag.isIgnored(warning,b.getLocWithOffset(4)));
}

TEST(PrirodaDiagnostics, LocationBoundariesAndAlternatingFileIds) {
    Environment env{};
    std::array<FileID,64> files{};
    for (FileID& file : files) file=env.add("range.h");
    for (unsigned step=0;step<files.size();++step) {
        const unsigned index=(step*37U)%64U;
        const FileID id=files[index];
        const SourceLocation start=env.source.getLocForStartOfFile(id);
        for (const int point : {0,3,8,16,0,16}) {
            const FileIDAndOffset actual=env.source.getDecomposedLoc(start.getLocWithOffset(point));
            EXPECT_EQ(id,actual.first);
            EXPECT_EQ(static_cast<unsigned>(point),actual.second);
        }
    }
    const SourceLocation loc=env.source.getLocForStartOfFile(files[0]);
    const SourceLocation expanded=env.source.createExpansionLoc(loc,loc,loc,5U);
    for (const int point : {0,4,2,4,0}) {
        const SourceLocation macro=expanded.getLocWithOffset(point);
        const FileIDAndOffset actual=env.source.getDecomposedLoc(macro);
        EXPECT_EQ(env.source.getFileID(macro),actual.first);
        EXPECT_EQ(static_cast<unsigned>(point),actual.second);
    }
    const FileIDAndOffset invalid=env.source.getDecomposedLoc(SourceLocation{});
    EXPECT_TRUE(invalid.first.isInvalid());
    EXPECT_EQ(0U,invalid.second);
}

TEST(PrirodaDiagnostics, IncludedLocationKeysAcrossRunsAndTableResets) {
    Environment env{};
    constexpr unsigned count=4096U;
    std::array<FileID,count> expansions{};
    for (const unsigned round : {0U,1U}) {
        if (round) env.source.clearIDTables();
        const FileID file=env.add("parent.cpp");
        env.source.setMainFileID(file);
        const SourceLocation base=env.source.getLocForStartOfFile(file);
        for (unsigned i=0;i<count;++i) {
            // Deliberately leave holes between runs of consecutive IDs.
            if (i%256U==0U) {
                for (unsigned gap=0;gap<257U;++gap) {
                    const SourceLocation unused=env.source.createExpansionLoc(base,base,base,1U);
                    static_cast<void>(unused);
                }
            }
            const int at=static_cast<int>((i+round)%13U);
            const SourceLocation start=base.getLocWithOffset(at);
            const SourceLocation position=env.source.createExpansionLoc(base,start,start,1U);
            expansions[i]=env.source.getFileID(position);
        }
        for (unsigned j=0;j<2U*count;++j) {
            const unsigned i=j<count?j:(j*3571U)%count;
            const FileIDAndOffset found=env.source.getDecomposedIncludedLoc(expansions[i]);
            ASSERT_EQ(found.first,file);
            ASSERT_EQ(found.second,(i+round)%13U);
        }
    }
}
} // namespace
