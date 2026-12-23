#pragma once
#include "network.hpp"
#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/Analysis/BlockFrequencyInfo.h>
#include <llvm/Analysis/PostDominators.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/PassManager.h>

namespace llvm {
class LoopInfo;
class TargetMachine;
}

namespace stx_boot {
[[nodiscard]] Visits visits_of(const llvm::BasicBlock& block,const llvm::BlockFrequencyInfo& frequencies);

// LLVM's own function analyses, computed again after its optimization
// pipeline has finished, because that pipeline's managers are gone by then.
//
// Lifetime. Results are computed on first use and belong to one function.
// Call retire before turning to the next function. In between, this
// scheduler moves instructions but never adds, removes or retargets a
// block. The CFG analyses (dominators, loops) therefore stay correct. The
// alias results hold no answer from one query to the next. A caller that
// batches queries must drop the batch before it moves anything.
class Proofs final {
public:
    // The machine answers what an operation costs. It is the one LLVM will
    // generate code with, and has to outlive this object.
    explicit Proofs(const llvm::TargetMachine& machine);
    Proofs(const Proofs&)=delete;
    Proofs& operator=(const Proofs&)=delete;
    [[nodiscard]] llvm::AAResults& aliases(llvm::Function& function);
    // Whether running op at place is safe even if the program would never
    // have reached op from there. For a load that includes a proof that its
    // whole address range is dereferenceable at place. The caller still
    // answers for writes in between, and must drop what LLVM's
    // dropUBImplyingAttrsAndMetadata drops when it moves op.
    [[nodiscard]] bool speculates(const llvm::Instruction& op,const llvm::Instruction& place);
    // Branch weights where a profile gave them, LLVM's static estimate
    // elsewhere. LLVM computes both in integers.
    [[nodiscard]] const llvm::BlockFrequencyInfo& frequencies(llvm::Function& function);
    [[nodiscard]] const llvm::DominatorTree& dominators(llvm::Function& function);
    [[nodiscard]] const llvm::PostDominatorTree& followers(llvm::Function& function);
    [[nodiscard]] const llvm::LoopInfo& loops(llvm::Function& function);
    [[nodiscard]] const llvm::TargetTransformInfo& costs(llvm::Function& function);
    void retire(llvm::Function& function);
private:
    llvm::FunctionAnalysisManager manager_{};
};
} // namespace stx_boot
