// Read a test module, apply the same two IR stages, and give it to a
// separate execution check. The compiler uses its own machine stage.
#include "shaper.hpp"
#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <memory>
#include <optional>
#include <string>

int main(const int argc,char** argv) {
    if (argc!=2) return 2;
    llvm::LLVMContext context{};
    llvm::SMDiagnostic error{};
    std::unique_ptr<llvm::Module> module=llvm::parseAssemblyFile(argv[1],error,context);
    if (!module) {
        error.print(argv[0],llvm::errs());
        return 3;
    }
    if (llvm::verifyModule(*module,&llvm::errs())) return 4;
    stx_boot::Scope owner{};
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    const llvm::Triple triple("aarch64-unknown-linux-gnu");
    std::string problem{};
#if LLVM_VERSION_MAJOR < 22
    const llvm::Target* target=llvm::TargetRegistry::lookupTarget(triple.str(),problem);
#else
    const llvm::Target* target=llvm::TargetRegistry::lookupTarget(triple,problem);
#endif
    if (!target) return 6;
    // Which operations fold is the generic target's answer.
    const std::unique_ptr<llvm::TargetMachine> machine((*target).createTargetMachine(
        triple,"generic","",llvm::TargetOptions{},std::nullopt));
    stx_boot::reshape(*module,*machine);
    if (llvm::verifyModule(*module,&llvm::errs())) return 5;
    (*module).print(llvm::outs(),nullptr);
    return 0;
}
