#include "folds.hpp"
#include "binder.hpp"
#include <algorithm>

namespace stx_boot {
using llvm::Instruction;
using llvm::Value;

void Folds::build(const llvm::Function& function,const llvm::TargetTransformInfo& costs) {
    folded_.clear();
    // The published budgets charged every operation.
    if (stx_gate::study().two_starts) return;
    using Costs=llvm::TargetTransformInfo;
    for (const llvm::BasicBlock& block : function) {
        for (const Instruction& op : block) {
            // Only work that may be placed freely can follow its readers.
            if ((*op.getType()).isVoidTy() || !movable(op)) continue;
            const llvm::InstructionCost cost=costs.getInstructionCost(&op,Costs::TCK_CodeSize);
            if (cost==llvm::InstructionCost(Costs::TCC_Free)) folded_.insert(&op);
        }
    }
}

bool Folds::has(const Value& value) const { return folded_.contains(&value); }

void Folds::sources(const Value& value,std::vector<const Value*>& out) const {
    // Everything met so far, with the part before next already looked at.
    std::vector<const Value*> met(1U,&value);
    out.clear();
    for (std::size_t next=0U;next<met.size();++next) {
        const Value& here=*met[next];
        const Instruction* op=llvm::dyn_cast<Instruction>(&here);
        const llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(&here);
        const bool name=phi && (*phi).getNumIncomingValues()==1U;
        if (!op || (!name && !has(here))) {
            if (op || llvm::isa<llvm::Argument>(here)) out.push_back(&here);
            continue;
        }
        for (const llvm::Use& use : (*op).operands()) {
            const Value* from=use.get();
            // Unreachable code can lead back to itself, so none is met twice.
            if (std::find(met.begin(),met.end(),from)==met.end()) met.push_back(from);
        }
    }
}

void Weaver::clear() {
    items_.clear();
    numbers_.clear();
}

void Weaver::add(Instruction& op,const unsigned home,const bool pinned) {
    numbers_.try_emplace(&op,static_cast<unsigned>(items_.size()));
    items_.push_back(Item{&op,home,pinned,false});
}

void Weaver::place(const unsigned index,std::vector<Item>& out) {
    if (items_[index].placed) return;
    steps_.assign(1U,Step{index,0U});
    while (!steps_.empty()) {
        Step& step=steps_.back();
        const Item current=items_[step.item];
        if (step.operand==(*current.instruction).getNumOperands()) {
            // Two readers can have led here before it was listed.
            if (!current.placed) {
                items_[step.item].placed=true;
                out.push_back(current);
            }
            steps_.pop_back();
            continue;
        }
        const Value* from=(*current.instruction).getOperand(step.operand);
        ++step.operand;
        const llvm::DenseMap<const Value*,unsigned>::const_iterator found=numbers_.find(from);
        if (found!=numbers_.end() && !items_[(*found).second].placed) steps_.push_back(Step{(*found).second,0U});
    }
}

void Weaver::before(const Instruction& reader,std::vector<Item>& out) {
    for (const llvm::Use& use : reader.operands()) {
        const llvm::DenseMap<const Value*,unsigned>::const_iterator found=numbers_.find(use.get());
        if (found!=numbers_.end()) place((*found).second,out);
    }
}

void Weaver::leaving(const unsigned home,std::vector<Item>& out) {
    for (unsigned k=0U;k<items_.size();++k) {
        if (items_[k].pinned && items_[k].home<=home) place(k,out);
    }
}

void Weaver::rest(std::vector<Item>& out) {
    for (unsigned k=0U;k<items_.size();++k) place(k,out);
}
} // namespace stx_boot
