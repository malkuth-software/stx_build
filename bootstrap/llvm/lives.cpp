#include "lives.hpp"
#include "binder.hpp"
#include <llvm/IR/CFG.h>
#include <algorithm>

namespace stx_boot {
using llvm::BasicBlock;
using llvm::Instruction;
using llvm::Value;
using stx_priroda::Bank;
using stx_priroda::Pressure;

Bank bank(const Value& value) {
    // The address of a fixed stack slot is part of the instruction that
    // uses it, not a value anyone keeps.
    if (const llvm::AllocaInst* slot=llvm::dyn_cast<llvm::AllocaInst>(&value)) {
        if ((*slot).isStaticAlloca()) return Bank::none;
    }
    const llvm::Type& type=*value.getType();
    if (type.isIntegerTy() || type.isPointerTy()) return Bank::integer;
    if (type.isVectorTy() || type.isFloatingPointTy()) return Bank::vector;
    return Bank::unknown;
}

namespace {
[[nodiscard]] bool alias(const Value& value) {
    const llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(&value);
    const bool other_name=phi && (*phi).getNumIncomingValues()==1U;
    return other_name;
}

void count(Pressure& live,const Bank bank) {
    live.integer+=static_cast<Index>(bank==Bank::integer);
    live.vector+=static_cast<Index>(bank==Bank::vector);
    live.unresolved+=static_cast<Index>(bank==Bank::unknown);
}

} // namespace

Index Lives::number(const Value& value) const {
    const llvm::DenseMap<const Value*,Index>::const_iterator found=numbers_.find(original(&value));
    if (found==numbers_.end()) return absent;
    return (*found).second;
}

void Lives::enroll(const Value& value) {
    if ((*value.getType()).isVoidTy() || (*value.getType()).isTokenTy() || alias(value) ||
        (*folds_).has(value)) return;
    const Bank kind=bank(value);
    if (kind==Bank::none) return;
    numbers_.try_emplace(&value,static_cast<Index>(banks_.size()));
    banks_.push_back(kind);
}

// Live at the start of this block, and so out of every block before it, up
// to the definition.
void Lives::reach(const BasicBlock& block,const Index value,const BasicBlock& home) {
    work_.assign(1U,&block);
    while (!work_.empty() && marks_<=mark_limit) {
        const BasicBlock& here=*work_.back();
        work_.pop_back();
        if (!blocks_[homes_.lookup(&here)].in.test_and_set(value)) continue;
        ++marks_;
        for (const BasicBlock* before : llvm::predecessors(&here)) {
            blocks_[homes_.lookup(before)].out.set(value);
            ++marks_;
            if (before!=&home) work_.push_back(before);
        }
    }
}

void Lives::trace(const Value& value,const BasicBlock& home) {
    const Index id=numbers_.lookup(&value);
    names_.assign(1U,&value);
    for (std::size_t k=0U;k<names_.size();++k) {
        for (const llvm::Use& use : (*names_[k]).uses()) {
            const Instruction* reader=llvm::dyn_cast<Instruction>(use.getUser());
            if (!reader) continue;
            if (alias(*reader) || (*folds_).has(*reader)) {
                // Read where that name is read. It may have two uses here.
                if (std::find(names_.begin(),names_.end(),reader)==names_.end()) names_.push_back(reader);
                continue;
            }
            const BasicBlock* where=(*reader).getParent();
            if (const llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(reader)) {
                // Read on the way out of the block it comes from.
                where=(*phi).getIncomingBlock(use);
                blocks_[homes_.lookup(where)].out.set(id);
            }
            if (where!=&home) reach(*where,id,home);
        }
    }
}

void Lives::build(const llvm::Function& function,const Folds& folds) {
    folds_=&folds;
    numbers_.clear();
    homes_.clear();
    banks_.clear();
    blocks_.clear();
    marks_=0U;
    current_=absent;
    known_=false;
    for (const llvm::Argument& value : function.args()) enroll(value);
    for (const BasicBlock& block : function) {
        homes_.try_emplace(&block,static_cast<Index>(blocks_.size()));
        blocks_.push_back(Block{});
        for (const Instruction& op : block) enroll(op);
    }
    places_.assign(banks_.size(),Place{});
    scanned_.clear();
    const BasicBlock& entry=function.getEntryBlock();
    for (const llvm::Argument& value : function.args()) {
        if (numbers_.contains(&value)) trace(value,entry);
    }
    // An argument is there before the first instruction.
    for (const llvm::Argument& value : function.args()) {
        const Index id=number(value);
        if (id!=absent && !value.use_empty()) blocks_.front().in.set(id);
    }
    for (const BasicBlock& block : function) {
        for (const Instruction& op : block) {
            if (numbers_.contains(&op)) trace(op,block);
            if (marks_>mark_limit) return;
        }
    }
    known_=true;
}

void Lives::scan(const BasicBlock& block) {
    if (!known_) return;
    for (const Index id : scanned_) places_[id]=Place{};
    scanned_.clear();
    current_=homes_.lookup(&block);
    const Block& here=blocks_[current_];
    // Positions are one higher here, so that zero is the start of the block.
    for (const Index id : here.in) {
        places_[id].born=0U;
        scanned_.push_back(id);
    }
    Index position=0U;
    for (const Instruction& op : block) {
        ++position;
        if (!llvm::isa<llvm::PHINode>(op) && !(*folds_).has(op)) {
            for (const llvm::Use& use : op.operands()) {
                (*folds_).sources(*use.get(),sources_);
                for (const Value* source : sources_) {
                    const Index id=number(*source);
                    if (id==absent) continue;
                    if (places_[id].born==absent) {
                        // Only unreachable code reads what never arrives.
                        places_[id].born=0U;
                        scanned_.push_back(id);
                    }
                    places_[id].last=position;
                }
            }
        }
        const Index own=alias(op)?absent:number(op);
        if (own==absent) continue;
        if (places_[own].born==absent) scanned_.push_back(own);
        places_[own].born=position;
    }
    // counts_[p] is what is live before the operation at position p.
    counts_.assign(position+2U,Pressure{});
    std::vector<Pressure> ends(position+2U,Pressure{});
    for (const Index id : scanned_) {
        const Place& place=places_[id];
        const Index last=here.out.test(id)?position+1U:place.last;
        if (last==absent || last<=place.born) continue;
        count(counts_[place.born+1U],banks_[id]);
        if (last+1U<ends.size()) count(ends[last+1U],banks_[id]);
    }
    for (std::size_t k=1U;k<counts_.size();++k) {
        counts_[k].integer+=counts_[k-1U].integer-ends[k].integer;
        counts_[k].vector+=counts_[k-1U].vector-ends[k].vector;
        counts_[k].unresolved+=counts_[k-1U].unresolved-ends[k].unresolved;
    }
}

Pressure Lives::before(const Index position) const {
    if (!known_ || position+1U>=counts_.size()) return Pressure{};
    return counts_[position+1U];
}

bool Lives::wanted(const Value& value,const Index position) const {
    const Index id=number(value);
    if (id==absent) return false;
    if (blocks_[current_].out.test(id)) return true;
    const bool later=places_[id].last!=absent && places_[id].last>position;
    return later;
}

Lives::Step Lives::descend(const Instruction& op,const BasicBlock& from,const BasicBlock& to) {
    Step step{&from,&to};
    // Its readers already count as readers of what a folded one was made of.
    if (!known_ || (*folds_).has(op)) return step;
    Block& above=blocks_[homes_.lookup(&from)];
    Block& below=blocks_[homes_.lookup(&to)];
    step.result=number(op);
    if (step.result!=absent) {
        step.result_left=above.out.test(step.result);
        step.result_entered=below.in.test(step.result);
        above.out.reset(step.result);
        below.in.reset(step.result);
    }
    for (const llvm::Use& use : op.operands()) {
        (*folds_).sources(*use.get(),sources_);
        for (const Value* source : sources_) {
            const Index id=number(*source);
            if (id==absent) continue;
            if (above.out.test_and_set(id)) step.leaves.push_back(id);
            if (below.in.test_and_set(id)) step.enters.push_back(id);
        }
    }
    return step;
}

void Lives::revert(const Step& step) {
    if (!known_) return;
    Block& above=blocks_[homes_.lookup(step.from)];
    Block& below=blocks_[homes_.lookup(step.to)];
    for (const Index id : step.leaves) above.out.reset(id);
    for (const Index id : step.enters) below.in.reset(id);
    if (step.result_left) above.out.set(step.result);
    if (step.result_entered) below.in.set(step.result);
}
} // namespace stx_boot
