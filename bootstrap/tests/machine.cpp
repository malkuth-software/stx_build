// Shape a test module and generate its code in the same process, as the
// private compiler does, so the levels above really reach the machine
// stage. LLVM 23 brings the hooks in its own patched MachineScheduler. For
// earlier releases the same three hooks are made here by deriving from
// LLVM's scheduler, and selected with -misched.
#include "ready_bridge.hpp"
#include "shaper.hpp"
#include <llvm/AsmParser/Parser.h>
#include <llvm/CodeGen/MachineScheduler.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <array>
#include <memory>
#include <string>

#if LLVM_VERSION_MAJOR < 23
namespace {
class Strategy final : public llvm::GenericScheduler {
public:
    using GenericScheduler::GenericScheduler;
    llvm::SUnit* pickNode(bool& top) override {
        if (!stx_llvm::owns(*DAG)) return GenericScheduler::pickNode(top);
        if ((*DAG).top()==(*DAG).bottom()) return nullptr;
        (void)Top.pickOnlyChoice();
        llvm::SUnit* unit=stx_llvm::pick(*DAG,Top);
        top=true;
        if ((*unit).isTopReady()) Top.removeReady(unit);
        if ((*unit).isBottomReady()) Bot.removeReady(unit);
        return unit;
    }
protected:
    bool tryCandidate(SchedCandidate& best,SchedCandidate& attempt,llvm::SchedBoundary* zone) const override {
        stx_llvm::generic(*DAG);
        return GenericScheduler::tryCandidate(best,attempt,zone);
    }
};

class Live final : public llvm::ScheduleDAGMILive {
public:
    using ScheduleDAGMILive::ScheduleDAGMILive;
    void schedule() override {
        buildDAGWithRegPressure();
        postProcessDAG();
        stx_llvm::Region region(*this);
        llvm::SmallVector<llvm::SUnit*,8> tops{};
        llvm::SmallVector<llvm::SUnit*,8> bottoms{};
        findRootsAndBiasEdges(tops,bottoms);
        (*SchedImpl).initialize(this);
        initQueues(tops,bottoms);
        bool top=false;
        while (llvm::SUnit* unit=(*SchedImpl).pickNode(top)) {
            scheduleMI(unit,top);
            (*SchedImpl).schedNode(unit,top);
            updateQueues(unit,top);
        }
        region.finish();
        placeDebugValues();
    }
    // LLVM 23 does this at the end of its sinking pass.
    void finalizeSchedule() override { stx_llvm::release(MF); }
};

llvm::ScheduleDAGInstrs* create(llvm::MachineSchedContext* context) {
    std::unique_ptr<Live> dag=std::make_unique<Live>(context,std::make_unique<Strategy>(context));
    // As in LLVM's own target hooks, only Arm64 clusters memory here.
    if (!(*(*context).MF).getTarget().getTargetTriple().isAArch64()) return dag.release();
    (*dag).addMutation(llvm::createLoadClusterDAGMutation((*dag).TII,(*dag).TRI));
    (*dag).addMutation(llvm::createStoreClusterDAGMutation((*dag).TII,(*dag).TRI));
    return dag.release();
}
llvm::MachineSchedRegistry entry("priroda","test hooks",create);
} // namespace
constexpr std::array<const char*,3> options{"machine","-verify-machineinstrs","-misched=priroda"};
#else
constexpr std::array<const char*,2> options{"machine","-verify-machineinstrs"};
#endif

int main(const int argc,char** argv) {
    if (argc!=5) return 2;
    llvm::InitializeAllTargetInfos();
    llvm::InitializeAllTargets();
    llvm::InitializeAllTargetMCs();
    llvm::InitializeAllAsmPrinters();
    llvm::cl::ParseCommandLineOptions(static_cast<int>(options.size()),options.data());
    llvm::LLVMContext context{};
    llvm::SMDiagnostic problem{};
    std::unique_ptr<llvm::Module> module=llvm::parseAssemblyFile(argv[3],problem,context);
    if (!module) {
        problem.print(argv[0],llvm::errs());
        return 3;
    }
    std::string error{};
    const llvm::Triple triple(argv[1]);
#if LLVM_VERSION_MAJOR < 22
    const llvm::Target* target=llvm::TargetRegistry::lookupTarget(triple.str(),error);
#else
    const llvm::Target* target=llvm::TargetRegistry::lookupTarget(triple,error);
#endif
    if (!target) return 4;
    std::unique_ptr<llvm::TargetMachine> machine((*target).createTargetMachine(
        triple,argv[2],"",llvm::TargetOptions{},llvm::Reloc::PIC_));
    (*module).setTargetTriple(triple);
    (*module).setDataLayout((*machine).createDataLayout());
    std::error_code failure{};
    llvm::raw_fd_ostream out(argv[4],failure);
    if (failure) return 5;
    stx_boot::Scope owner{};
    if (triple.isAArch64()) stx_boot::reshape(*module,*machine);
    llvm::legacy::PassManager passes{};
    if ((*machine).addPassesToEmitFile(passes,out,nullptr,llvm::CodeGenFileType::ObjectFile)) return 6;
    passes.run(*module);
    return 0;
}
