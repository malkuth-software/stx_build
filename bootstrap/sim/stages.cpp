// A compiler with its stages laid out one after another, so a simulator can
// measure each. It is linked from Clang's and LLVM's own libraries. The only
// output is a digest of what every stage produced, which must agree between
// versions of the program and with a run outside the simulator.
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Basic/LangOptions.h>
#include <clang/CodeGen/CodeGenAction.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/FrontendActions.h>
#include <clang/Lex/Lexer.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {
using Digest=std::uint64_t;

void fold(Digest& digest,const llvm::StringRef bytes) {
    for (const char c : bytes) {
        digest^=static_cast<unsigned char>(c);
        digest*=1099511628211ULL;
    }
}

// The simulator stops here between stages. On real hardware the encoding is
// undefined, so it runs only when asked for.
void boundary(const bool simulated) {
    if (!simulated) return;
    asm volatile("mov x0, #0\n .inst 0xff210110" : : : "x0","x1","memory");
}

[[nodiscard]] Digest lex(const llvm::MemoryBuffer& text,const unsigned times) {
    clang::LangOptions options{};
    options.CPlusPlus=1;
    options.CPlusPlus11=1;
    options.CPlusPlus14=1;
    options.CPlusPlus17=1;
    options.Bool=1;
    Digest digest=14695981039346656037ULL;
    for (unsigned round=0U;round<times;++round) {
        clang::Lexer lexer(clang::SourceLocation(),options,text.getBufferStart(),
                           text.getBufferStart(),text.getBufferEnd());
        clang::Token token{};
        bool last=false;
        while (!last) {
            last=lexer.LexFromRawLexer(token);
            digest=(digest^(Digest{static_cast<unsigned>(token.getKind())}<<20U)^token.getLength())*1099511628211ULL;
        }
    }
    return digest;
}

[[nodiscard]] std::unique_ptr<clang::CompilerInstance> frontend(const char* path) {
    const std::array<const char*,14> arguments{
        "-triple","aarch64-unknown-linux-gnu","-emit-llvm-only","-O2","-disable-llvm-passes","-std=c++17",
        "-nostdsysteminc","-nobuiltininc","-fno-rtti","-mrelocation-model","static","-x","c++",path};
    std::shared_ptr<clang::CompilerInvocation> invocation=std::make_shared<clang::CompilerInvocation>();
    clang::DiagnosticOptions options{};
    llvm::IntrusiveRefCntPtr<clang::DiagnosticsEngine> problems=
        clang::CompilerInstance::createDiagnostics(*llvm::vfs::getRealFileSystem(),options);
    if (!clang::CompilerInvocation::CreateFromArgs(*invocation,arguments,*problems)) return nullptr;
    std::unique_ptr<clang::CompilerInstance> compiler=std::make_unique<clang::CompilerInstance>(invocation);
    (*compiler).createDiagnostics();
    return compiler;
}

[[nodiscard]] std::string print(const llvm::Module& module) {
    std::string text{};
    llvm::raw_string_ostream out(text);
    module.print(out,nullptr);
    return text;
}
} // namespace

int main(const int argc,char** argv) {
    if (argc!=4) {
        std::fputs("usage: stages plain|simulated INPUT LEXER_ROUNDS\n",stderr);
        return 2;
    }
    const bool simulated=std::strcmp(argv[1],"simulated")==0;
    const unsigned rounds=static_cast<unsigned>(std::strtoul(argv[3],nullptr,10));
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    LLVMInitializeAArch64AsmPrinter();
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> text=llvm::MemoryBuffer::getFile(argv[2]);
    if (!text) return 3;
    std::unique_ptr<clang::CompilerInstance> check=frontend(argv[2]);
    std::unique_ptr<clang::CompilerInstance> compiler=frontend(argv[2]);
    if (!check || !compiler) return 4;
    std::array<Digest,4> digests{};

    boundary(simulated);
    digests[0U]=lex(**text,rounds);
    boundary(simulated);
    clang::SyntaxOnlyAction syntax{};
    const bool parsed=(*check).ExecuteAction(syntax);
    boundary(simulated);
    if (!parsed) return 5;
    llvm::LLVMContext context{};
    clang::EmitLLVMOnlyAction emit(&context);
    const bool emitted=(*compiler).ExecuteAction(emit);
    std::unique_ptr<llvm::Module> module=emit.takeModule();
    boundary(simulated);
    if (!emitted || !module) return 6;
    digests[1U]=14695981039346656037ULL;
    fold(digests[1U],print(*module));

    std::string problem{};
    const llvm::Triple triple("aarch64-unknown-linux-gnu");
    const llvm::Target* target=llvm::TargetRegistry::lookupTarget(triple,problem);
    if (!target) return 7;
    std::unique_ptr<llvm::TargetMachine> machine((*target).createTargetMachine(
        triple,"generic","",llvm::TargetOptions{},llvm::Reloc::Static,std::nullopt,llvm::CodeGenOptLevel::Default));
    boundary(simulated);
    {
        llvm::LoopAnalysisManager loops{};
        llvm::FunctionAnalysisManager functions{};
        llvm::CGSCCAnalysisManager groups{};
        llvm::ModuleAnalysisManager modules{};
        llvm::PassBuilder builder(machine.get());
        builder.registerModuleAnalyses(modules);
        builder.registerCGSCCAnalyses(groups);
        builder.registerFunctionAnalyses(functions);
        builder.registerLoopAnalyses(loops);
        builder.crossRegisterProxies(loops,functions,groups,modules);
        llvm::ModulePassManager passes=builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2);
        passes.run(*module,modules);
    }
    boundary(simulated);
    digests[2U]=14695981039346656037ULL;
    fold(digests[2U],print(*module));

    llvm::SmallVector<char,0U> object{};
    llvm::raw_svector_ostream out(object);
    boundary(simulated);
    llvm::legacy::PassManager code{};
    if ((*machine).addPassesToEmitFile(code,out,nullptr,llvm::CodeGenFileType::ObjectFile)) return 8;
    code.run(*module);
    boundary(simulated);
    digests[3U]=14695981039346656037ULL;
    fold(digests[3U],llvm::StringRef(object.data(),object.size()));
    std::printf("lexer %016llx\nir %016llx\noptimized %016llx\nobject %016llx %zu bytes\n",
                static_cast<unsigned long long>(digests[0U]),static_cast<unsigned long long>(digests[1U]),
                static_cast<unsigned long long>(digests[2U]),static_cast<unsigned long long>(digests[3U]),object.size());
    std::fflush(stdout);
    std::_Exit(0);
}
