// Instrument an isolated, already optimized module. Every defined function
// and block uses the same ordinal as stx-flow. The output is a separate
// profiling build. Neither scheduled code nor source is changed here.
#include <llvm/ADT/StringExtras.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/ProfileData/InstrProf.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SHA256.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>
#include <array>
#include <charconv>
#include <cstdint>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace llvm;

// Carry the first seven digest bytes in the existing instrumentation
// field. Reserve zero and the original unbound tag (one). This is an
// input mismatch check, never an authenticity guarantee.
[[nodiscard]] std::uint64_t identity(const MemoryBufferRef file) {
    const StringRef raw=file.getBuffer();
    const ArrayRef<std::uint8_t> bytes=llvm::arrayRefFromStringRef(raw);
    const std::array<std::uint8_t,32> digest=llvm::SHA256::hash(bytes);
    std::uint64_t value=0;
    for (std::uint32_t i=0;i<7U;++i) value=(value<<8U)|digest[i];
    const std::uint64_t tag=value+2U;
    return tag;
}

void count(Module& module,const std::uint32_t unit,const std::uint64_t tag) {
    std::uint32_t id=0;
    std::uint32_t blocks=0;
    std::uint32_t skipped=0;
    LLVMContext& context=module.getContext();
    Function* record=Intrinsic::getOrInsertDeclaration(&module,Intrinsic::instrprof_increment);
    for (Function& fn : module) {
        if (fn.isDeclaration()) continue;
        if (fn.size()>262144U-blocks) throw std::length_error("block count");
        const std::uint32_t n=static_cast<std::uint32_t>(fn.size());
        blocks+=n;
        const std::string label="stx."+std::to_string(unit)+"."+std::to_string(id);
        ++id;
        if (fn.hasFnAttribute(Attribute::Naked) || fn.hasAvailableExternallyLinkage()) {
            skipped+=n;
            continue;
        }
        GlobalVariable* name=nullptr;
        std::uint32_t slot=0;
        for (BasicBlock& bb : fn) {
            const BasicBlock::iterator start=bb.getFirstInsertionPt();
            if (start==bb.end()) {
                ++slot;
                ++skipped;
                continue;
            }
            if (name==nullptr) name=createPGOFuncNameVar(fn,label);
            IRBuilder<> writer(context);
            writer.SetInsertPoint(&bb,start);
            writer.CreateCall(record,{name,writer.getInt64(tag),writer.getInt32(n),writer.getInt32(slot)});
            ++slot;
        }
    }
    outs() << unit << ' ' << id << ' ' << blocks << ' ' << skipped << '\n';
}

int run(const int argc,char** argv) {
    if (argc!=4) {
        errs() << "usage: stx-count UNIT INPUT.bc NEW.bc\n";
        return 2;
    }
    const std::string_view field(argv[1]);
    std::uint32_t unit{};
    const char* end=field.data()+field.size();
    const std::from_chars_result parsed=std::from_chars(field.data(),end,unit);
    if (parsed.ec!=std::errc{} || parsed.ptr!=end) throw std::invalid_argument("invalid unit");
    std::uint64_t size=0;
    if (sys::fs::file_size(argv[2],size) || !size || size>(512ULL<<20U))
        throw std::length_error("input size");
    LLVMContext context{};
    SMDiagnostic diagnostic{};
    ErrorOr<std::unique_ptr<MemoryBuffer>> input=MemoryBuffer::getFile(argv[2]);
    if (!input) throw std::runtime_error(input.getError().message());
    const MemoryBufferRef file=(*input.get()).getMemBufferRef();
    if (file.getBufferSize()!=size) throw std::length_error("changed input");
    std::unique_ptr<Module> module=parseIR(file,diagnostic,context);
    if (!module) {
        diagnostic.print("stx-count",errs());
        return 1;
    }
    if (verifyModule(*module,&errs())) return 1;
    count(*module,unit,identity(file));
    if (verifyModule(*module,&errs())) return 1;
    std::error_code error{};
    raw_fd_ostream output(argv[3],error,sys::fs::CD_CreateNew);
    if (error) throw std::runtime_error(error.message());
    WriteBitcodeToFile(*module,output);
    output.close();
    if (output.has_error()) {
        output.clear_error();
        return 1;
    }
    return 0;
}
}

int main(const int argc,char** argv) {
    try {
        const int status=run(argc,argv);
        return status;
    } catch (const std::exception& error) {
        llvm::errs() << error.what() << '\n';
        return 1;
    }
}
