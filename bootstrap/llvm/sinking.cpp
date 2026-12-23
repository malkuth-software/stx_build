#include "sinking.hpp"
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/Analysis/MemoryLocation.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/CFG.h>
#include <algorithm>

namespace stx_boot {
namespace {
using llvm::BasicBlock;
using llvm::Instruction;

// Running it less often changes nothing but the time. It need not be safe
// to run everywhere, since it will never run where it did not before.
[[nodiscard]] bool detachable(const Instruction& op) {
    if (op.isTerminator() || op.isEHPad() || llvm::isa<llvm::PHINode,llvm::AllocaInst>(op)) return false;
    if ((*op.getType()).isTokenTy() || op.mayHaveSideEffects() || op.use_empty()) return false;
    if (const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(&op)) {
        if ((*call).isConvergent() || (*call).hasOperandBundles() || (*call).mayReadFromMemory()) return false;
    }
    if (!op.mayReadFromMemory()) return true;
    const llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(&op);
    return load && (*load).isSimple();
}
} // namespace

namespace {
void remain(Sinking& totals,const Sinking& held) {
    totals.held_effect+=held.held_effect;
    totals.held_needed+=held.held_needed;
    totals.held_memory+=held.held_memory;
    totals.held_later+=held.held_later;
    totals.held_price+=held.held_price;
    totals.held_limit+=held.held_limit;
    totals.held_twin+=held.held_twin;
    totals.held_pair+=held.held_pair;
}
} // namespace

bool Sinker::prepare(BasicBlock& block) {
    sides_.clear();
    const Instruction& end=*block.getTerminator();
    if (block.isEHPad() || !branches(end) || end.getNumSuccessors()<2U) return false;
    for (BasicBlock* to : llvm::successors(&block)) {
        if (enterable(*to) && (*to).getSinglePredecessor()==&block) sides_.push_back(Side{to});
    }
    return !sides_.empty();
}

Index Sinker::reader_side(const Instruction& op,const llvm::DominatorTree& dominators) {
    Index side=absent;
    names_.assign(1U,&op);
    for (std::size_t k=0U;k<names_.size();++k) {
        for (const llvm::Use& use : (*names_[k]).uses()) {
            const Instruction& reader=*llvm::cast<Instruction>(use.getUser());
            const BasicBlock* where=reader.getParent();
            if (const llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(&reader)) {
                // One way in makes it another name. Otherwise the value is
                // read at the end of the block it comes from.
                if ((*phi).getNumIncomingValues()==1U && names_.size()<64U) {
                    names_.push_back(phi);
                    continue;
                }
                where=(*phi).getIncomingBlock(use);
            }
            Index found=absent;
            for (Index s=0U;s<sides_.size();++s) {
                if (dominators.dominates(sides_[s].block,where)) found=s;
            }
            if (found==absent || (side!=absent && side!=found)) return absent;
            side=found;
        }
    }
    return side;
}

bool Sinker::overwritten(const Instruction& op,llvm::AAResults& aliases) const {
    if (!op.mayReadFromMemory()) return false;
    const llvm::MemoryLocation where=llvm::MemoryLocation::get(&op);
    for (const Instruction* writer : writers_) {
        if (llvm::isModSet(aliases.getModRefInfo(writer,where))) return true;
    }
    return false;
}

Index Sinker::moved_to(const Instruction& op) const noexcept {
    for (const Move& move : moves_) {
        if (move.instruction==&op) return move.side;
    }
    return absent;
}

namespace {
// A subtraction and a comparison of the same two values become one
// flag-setting subtraction on Arm64 while they share a block.
[[nodiscard]] bool compares_alike(const Instruction& sub,const Instruction& other) {
    if (sub.getOpcode()!=Instruction::Sub || !llvm::isa<llvm::ICmpInst>(other)) return false;
    const llvm::Value* a=sub.getOperand(0U);
    const llvm::Value* b=sub.getOperand(1U);
    const bool same=(other.getOperand(0U)==a && other.getOperand(1U)==b) ||
                    (other.getOperand(0U)==b && other.getOperand(1U)==a);
    return same;
}
} // namespace

bool Sinker::twinned(const Instruction& op,const BasicBlock& block,const Index side) const {
    if (!op.getNumOperands()) return false;
    for (const llvm::User* user : (*op.getOperand(0U)).users()) {
        const Instruction* other=llvm::dyn_cast<Instruction>(user);
        if (other && other!=&op && (*other).getParent()==&block && compares_alike(op,*other)) return true;
        if (!other || other==&op || !(*other).isIdenticalTo(&op)) continue;
        if ((*other).getParent()==&block) return true;
        const Index went=moved_to(*other);
        if (went!=absent && went!=side) return true;
    }
    return false;
}

void Sinker::survey(const BasicBlock& block) {
    reads_.clear();
    for (const Instruction& op : block) {
        const llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(&op);
        if (!load || !(*load).isSimple()) continue;
        const llvm::LocationSize width=llvm::MemoryLocation::get(load).Size;
        if (!width.hasValue() || !width.isPrecise() || width.isScalable()) continue;
        std::int64_t offset=0;
        const llvm::Value* object=llvm::GetPointerBaseWithConstantOffset((*load).getPointerOperand(),offset,
                                                                         block.getDataLayout());
        reads_.push_back(Read{load,object,offset,width.getValue().getFixedValue()});
    }
}

bool Sinker::partnered(const llvm::LoadInst& load,const BasicBlock& block,const Index side) const {
    const Read* own=nullptr;
    for (const Read& read : reads_) {
        if (read.load==&load) own=&read;
    }
    if (!own) return false;
    for (const Read& read : reads_) {
        if (read.load==&load || read.object!=(*own).object || read.bytes!=(*own).bytes) continue;
        const std::uint64_t low=static_cast<std::uint64_t>(std::min(read.offset,(*own).offset));
        const std::uint64_t high=static_cast<std::uint64_t>(std::max(read.offset,(*own).offset));
        if (high-low!=(*own).bytes) continue;
        if ((*read.load).getParent()==&block) return true;
        const Index went=moved_to(*read.load);
        if (went!=absent && went!=side) return true;
    }
    return false;
}

bool Sinker::paired(const Instruction& op,const BasicBlock& block,const Index side) const {
    if (reads_.size()>read_limit) return llvm::isa<llvm::LoadInst>(op);
    if (const llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(&op)) return partnered(*load,block,side);
    // The only reader of such a load leaves it with nothing to do here, and
    // LLVM's machine sinking then takes the load after it.
    for (const llvm::Use& use : op.operands()) {
        const llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(use.get());
        if (load && (*load).getParent()==&block && (*load).hasOneUse() && partnered(*load,block,side)) return true;
    }
    return false;
}

void Sinker::undo(const std::size_t keep,Lives& lives) {
    while (moves_.size()>keep) {
        const Move& move=moves_.back();
        lives.revert(move.step);
        (*move.instruction).moveBefore((*move.next).getIterator());
        moves_.pop_back();
    }
}

// Each way out pays for the block and then, if work went there, for the
// block behind it. None may get later, and none can do more.
stx_gate::Decision Sinker::judge(BasicBlock& block,const stx_gate::Price& old,const llvm::DataLayout& layout,
                                 llvm::AAResults& aliases,Windows& windows,Lives& lives,
                                 const Folds& folds) {
    const stx_priroda::Budget limits=stx_priroda::budget(target());
    for (Side& side : sides_) side.touched=false;
    for (const Move& move : moves_) sides_[move.side].touched=true;
    const stx_gate::Price shorter=windows.measure(block,layout,aliases,lives,folds);
    stx_gate::Decision result{};
    result.same_order=false;
    result.before=old;
    result.proposed=shorter;
    result.movement=stx_gate::compare(old,shorter,limits,true);
    result.verdict=stx_gate::Verdict::equal;
    bool elsewhere=false;
    for (const BasicBlock* to : llvm::successors(&block)) {
        Index side=absent;
        for (Index s=0U;s<sides_.size();++s) {
            if (sides_[s].block==to && sides_[s].touched) side=s;
        }
        if (side==absent) elsewhere=true;
    }
    if (elsewhere) result.verdict=stx_gate::judge(old,shorter,limits,true,false);
    for (const Side& side : sides_) {
        if (!side.touched) continue;
        stx_gate::Price path=old;
        stx_gate::append(path,side.before);
        const stx_gate::Price longer=windows.measure(*side.block,layout,aliases,lives,folds);
        stx_gate::Price changed=shorter;
        stx_gate::append(changed,longer);
        stx_gate::merge(result.movement,stx_gate::compare(path,changed,limits,true));
        result.verdict=stx_gate::both(result.verdict,stx_gate::judge(path,changed,limits,true,false));
        // The record shows every block involved, each of them once.
        stx_gate::append(result.before,side.before);
        stx_gate::append(result.proposed,longer);
    }
    return result;
}

Sinking Sinker::walk(BasicBlock& block,const stx_gate::Price& old,const llvm::DataLayout& layout,Proofs& proofs,
                  Windows& windows,Lives& lives,const Folds& folds,const bool separately) {
    llvm::Function& function=*block.getParent();
    llvm::AAResults& aliases=proofs.aliases(function);
    const llvm::DominatorTree& dominators=proofs.dominators(function);
    Sinking held{};
    Index attempts=0U;
    writers_.clear();
    survey(block);
    // Backward, so a reader has moved before the work it reads is asked.
    Instruction* at=(*block.getTerminator()).getPrevNode();
    while (at) {
        Instruction& op=*at;
        at=op.getPrevNode();
        if (!detachable(op)) {
            held.held_effect+=static_cast<Cost>(emits(op,folds));
            if (op.mayWriteToMemory()) writers_.push_back(&op);
            continue;
        }
        const Index side=reader_side(op,dominators);
        if (side==absent) {
            ++held.held_needed;
            continue;
        }
        if (overwritten(op,aliases)) {
            ++held.held_memory;
            continue;
        }
        if (twinned(op,block,side)) {
            ++held.held_twin;
            continue;
        }
        if (paired(op,block,side)) {
            ++held.held_pair;
            continue;
        }
        const BasicBlock::iterator place=(*sides_[side].block).getFirstInsertionPt();
        if (place==(*sides_[side].block).end()) continue;
        if (separately && attempts==attempt_limit) {
            ++held.held_limit;
            continue;
        }
        moves_.push_back(Move{&op,op.getNextNode(),side,lives.descend(op,block,*sides_[side].block)});
        op.moveBefore(*sides_[side].block,place);
        if (!separately) continue;
        ++attempts;
        const stx_gate::Decision decision=judge(block,old,layout,aliases,windows,lives,folds);
        // A folded operation saves nothing by itself, but what it was made
        // from can only follow once it has gone.
        if (decision.verdict==stx_gate::Verdict::improved ||
            (folds.has(op) && decision.verdict==stx_gate::Verdict::equal)) continue;
        undo(moves_.size()-1U,lives);
        const bool later=decision.movement.lower_rose || decision.movement.upper_rose;
        held.held_later+=static_cast<Cost>(later);
        held.held_price+=static_cast<Cost>(!later);
    }
    return held;
}

void Sinker::settle(BasicBlock& block,const llvm::BlockFrequencyInfo& frequencies,const Folds& folds,
                    Sinking& totals) {
    const Cost here=visits_of(block,frequencies).parts;
    for (const Move& move : moves_) {
        Instruction& op=*move.instruction;
        // Single-entry names of the value now stand above it. Use the value.
        // Replacing one can turn a name of that name into another.
        bool found=true;
        while (found) {
            found=false;
            for (llvm::User* user : op.users()) {
                llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(user);
                if (!phi || (*phi).getNumIncomingValues()!=1U) continue;
                (*phi).replaceAllUsesWith(&op);
                (*phi).eraseFromParent();
                ++totals.renamed;
                found=true;
                break;
            }
        }
        if (folds.has(op)) continue;
        ++totals.sunk;
        totals.sunk_loads+=static_cast<Cost>(llvm::isa<llvm::LoadInst>(op));
        const Cost there=visits_of(*op.getParent(),frequencies).parts;
        Index unused=0U;
        add(totals.work_removed,scale(256U,Visits{here-std::min(here,there)}),unused);
    }
    ++totals.blocks;
}

void Sinker::run(llvm::Function& function,const llvm::DataLayout& layout,Proofs& proofs,Windows& windows,
                 Lives& lives,const Folds& folds,Sinking& totals) {
    const llvm::BlockFrequencyInfo& frequencies=proofs.frequencies(function);
    const llvm::ReversePostOrderTraversal<llvm::Function*> order(&function);
    for (BasicBlock* at : order) {
        BasicBlock& block=*at;
        if (!prepare(block)) continue;
        ++totals.branches;
        llvm::AAResults& aliases=proofs.aliases(function);
        const stx_gate::Price old=windows.measure(block,layout,aliases,lives,folds);
        for (Side& side : sides_) side.before=windows.measure(*side.block,layout,aliases,lives,folds);
        moves_.clear();
        Sinking held=walk(block,old,layout,proofs,windows,lives,folds,false);
        if (moves_.empty()) {
            remain(totals,held);
            continue;
        }
        stx_gate::Decision decision=judge(block,old,layout,aliases,windows,lives,folds);
        if (decision.verdict!=stx_gate::Verdict::improved) {
            undo(0U,lives);
            // Refused as a whole. Some of it may still win by itself.
            held=walk(block,old,layout,proofs,windows,lives,folds,true);
            if (moves_.empty()) {
                remain(totals,held);
                totals.gate.note(decision);
                continue;
            }
            decision=judge(block,old,layout,aliases,windows,lives,folds);
            if (decision.verdict!=stx_gate::Verdict::improved) {
                // Only folded operations moved, for nothing.
                undo(0U,lives);
                remain(totals,held);
                totals.gate.note(decision);
                continue;
            }
        }
        totals.gate.note(decision);
        remain(totals,held);
        settle(block,frequencies,folds,totals);
    }
}
} // namespace stx_boot
