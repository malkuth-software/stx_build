#include "proofs.hpp"
#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/BasicAliasAnalysis.h>
#include <llvm/Analysis/BranchProbabilityInfo.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/ScopedNoAliasAA.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/Analysis/TypeBasedAliasAnalysis.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/PassInstrumentation.h>
#include <llvm/Target/TargetMachine.h>

namespace stx_boot {
namespace {
template<typename Pass>
struct Default {
    [[nodiscard]] Pass operator()() const { return Pass(); }
};

struct Machine {
    const llvm::TargetMachine& machine;
    [[nodiscard]] llvm::TargetIRAnalysis operator()() const { return machine.getTargetIRAnalysis(); }
};

// The order decides only which proof answers first.
struct Aliases {
    [[nodiscard]] llvm::AAManager operator()() const {
        llvm::AAManager result{};
        result.registerFunctionAnalysis<llvm::BasicAA>();
        result.registerFunctionAnalysis<llvm::ScopedNoAliasAA>();
        result.registerFunctionAnalysis<llvm::TypeBasedAA>();
        return result;
    }
};
} // namespace

Visits visits_of(const llvm::BasicBlock& block,const llvm::BlockFrequencyInfo& frequencies) {
    return visits(frequencies.getBlockFreq(&block).getFrequency(),frequencies.getEntryFreq().getFrequency());
}

Proofs::Proofs(const llvm::TargetMachine& machine) {
    manager_.registerPass(Default<llvm::PassInstrumentationAnalysis>{});
    manager_.registerPass(Machine{machine});
    manager_.registerPass(Default<llvm::TargetLibraryAnalysis>{});
    manager_.registerPass(Default<llvm::AssumptionAnalysis>{});
    manager_.registerPass(Default<llvm::DominatorTreeAnalysis>{});
    manager_.registerPass(Default<llvm::PostDominatorTreeAnalysis>{});
    manager_.registerPass(Default<llvm::LoopAnalysis>{});
    manager_.registerPass(Default<llvm::BranchProbabilityAnalysis>{});
    manager_.registerPass(Default<llvm::BlockFrequencyAnalysis>{});
    manager_.registerPass(Default<llvm::BasicAA>{});
    manager_.registerPass(Default<llvm::ScopedNoAliasAA>{});
    manager_.registerPass(Default<llvm::TypeBasedAA>{});
    manager_.registerPass(Aliases{});
}

llvm::AAResults& Proofs::aliases(llvm::Function& function) {
    return manager_.getResult<llvm::AAManager>(function);
}

bool Proofs::speculates(const llvm::Instruction& op,const llvm::Instruction& place) {
    // The manager's interface is not const. Nothing is changed here.
    llvm::Function& function=const_cast<llvm::Function&>(*op.getFunction());
    return llvm::isSafeToSpeculativelyExecute(&op,&place,&manager_.getResult<llvm::AssumptionAnalysis>(function),
        &manager_.getResult<llvm::DominatorTreeAnalysis>(function),
        &manager_.getResult<llvm::TargetLibraryAnalysis>(function));
}

const llvm::BlockFrequencyInfo& Proofs::frequencies(llvm::Function& function) {
    return manager_.getResult<llvm::BlockFrequencyAnalysis>(function);
}

const llvm::DominatorTree& Proofs::dominators(llvm::Function& function) {
    return manager_.getResult<llvm::DominatorTreeAnalysis>(function);
}

const llvm::PostDominatorTree& Proofs::followers(llvm::Function& function) {
    return manager_.getResult<llvm::PostDominatorTreeAnalysis>(function);
}

const llvm::LoopInfo& Proofs::loops(llvm::Function& function) {
    return manager_.getResult<llvm::LoopAnalysis>(function);
}

const llvm::TargetTransformInfo& Proofs::costs(llvm::Function& function) {
    return manager_.getResult<llvm::TargetIRAnalysis>(function);
}

void Proofs::retire(llvm::Function& function) {
    manager_.clear(function,function.getName());
}
} // namespace stx_boot
