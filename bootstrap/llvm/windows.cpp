#include "windows.hpp"
#include <stx_priroda/dispatch.hpp>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/ErrorHandling.h>
#include <algorithm>
#include <array>
#include <limits>

namespace stx_boot {
namespace {
using namespace stx_priroda::dispatch;
using llvm::Instruction;
using llvm::Value;
using stx_priroda::Architecture;
using stx_priroda::Budget;
using stx_priroda::Tick;
constexpr Architecture target=Architecture::arm64;

[[nodiscard]] Bank bank(const Value& value) {
    const llvm::Type& type=*value.getType();
    if (type.isIntegerTy() || type.isPointerTy()) return Bank::integer;
    if (type.isVectorTy() || type.isFloatingPointTy()) return Bank::vector;
    return Bank::unknown;
}

[[nodiscard]] Service transform(const Instruction& op) {
    switch (op.getOpcode()) {
    case Instruction::Mul:
    case Instruction::FMul: return Service{Lane::product,3U,0U,0U};
    case Instruction::UDiv:
    case Instruction::SDiv:
    case Instruction::URem:
    case Instruction::SRem:
    case Instruction::FDiv: return Service{Lane::product,12U,0U,0U};
    default: return Service{};
    }
}

[[nodiscard]] Op transfer(Instruction& instruction,llvm::Type* type,
                          const llvm::DataLayout& layout,const bool store) {
    const llvm::TypeSize size=layout.getTypeStoreSize(type);
    if (size.isScalable()) return Op{&instruction};
    const Cost bytes=size.getFixedValue();
    if (!bytes || bytes>Cost{maximum_delay}*16U) return Op{&instruction};
    const Index lines=static_cast<Index>(1U+(bytes-1U)/64U);
    const Index charge=store?lines:4U*lines;
    const Index padding=store?0U:lines;
    const Kind kind=store?Kind::store:Kind::load;
    return Op{&instruction,kind,Service{Lane::memory,charge,padding,0U}};
}

[[nodiscard]] bool admissible(const Cost length,const Cost operands) {
    const bool fits=length<=stx_priroda::maximum_sites && operands+2U*length<=stx_priroda::maximum_operands &&
                    operands+2U*length<=edge_limit;
    return fits;
}

void join(stx_gate::Price& total,const stx_gate::Price& next) {
    total.finish.minimum+=next.finish.minimum;
    total.finish.padded+=next.finish.padded;
    total.peak.integer=std::max(total.peak.integer,next.peak.integer);
    total.peak.vector=std::max(total.peak.vector,next.peak.vector);
    total.peak.unresolved=std::max(total.peak.unresolved,next.peak.unresolved);
}

// Whether the proof of independence rests on the access types alone.
[[nodiscard]] bool typed(llvm::BatchAAResults& proofs,llvm::MemoryLocation first,llvm::MemoryLocation second) {
    if (!first.AATags.TBAA || !second.AATags.TBAA) return false;
    first.AATags.TBAA=nullptr;
    second.AATags.TBAA=nullptr;
    const bool needed=proofs.alias(first,second)!=llvm::AliasResult::NoAlias;
    return needed;
}

void classify(const Instruction& op,Memory& totals) {
    if (!op.mayReadOrWriteMemory()) return;
    if (llvm::isa<llvm::CallBase>(op) && !llvm::isa<llvm::IntrinsicInst>(op)) ++totals.fence_call;
    else if (op.isVolatile() || op.isAtomic()) ++totals.fence_ordered;
    else if (llvm::isa<llvm::LoadInst,llvm::StoreInst>(op)) ++totals.fence_unsized;
    else ++totals.fence_effect;
}

void weigh(Dates& total,const Dates& cost,const Visits visits) {
    constexpr Cost unit=256U;
    Index ignored=0U;
    add(total.minimum,scale(cost.minimum*unit,visits),ignored);
    add(total.padded,scale(cost.padded*unit,visits),ignored);
}

[[nodiscard]] bool chain(const Op& first,const Op& next) {
    if (first.kind!=Kind::arithmetic || next.kind!=Kind::arithmetic) return false;
    const Instruction& op=*first.instruction;
    const bool private_value=op.hasOneUse() && *op.user_begin()==next.instruction;
    return private_value;
}
} // namespace

bool movable(const Instruction& op) {
    if (!(op.isBinaryOp() || op.isCast() || llvm::isa<llvm::CmpInst,llvm::GetElementPtrInst,
          llvm::SelectInst,llvm::ExtractValueInst,llvm::InsertValueInst,
          llvm::ExtractElementInst,llvm::InsertElementInst,llvm::ShuffleVectorInst>(op))) return false;
    const bool safe=!op.mayReadOrWriteMemory() && !op.mayHaveSideEffects() &&
                    llvm::isSafeToSpeculativelyExecute(&op);
    return safe;
}

Op describe(Instruction& instruction,const llvm::DataLayout& layout) {
    if (llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(&instruction)) {
        if ((*load).isSimple()) return transfer(instruction,(*load).getType(),layout,false);
    } else if (llvm::StoreInst* store=llvm::dyn_cast<llvm::StoreInst>(&instruction)) {
        if ((*store).isSimple()) return transfer(instruction,(*(*store).getValueOperand()).getType(),layout,true);
    } else if (llvm::CallInst* call=llvm::dyn_cast<llvm::CallInst>(&instruction)) {
        const llvm::Function* child=(*call).getCalledFunction();
        if (child && !(*child).isIntrinsic() && !(*call).isInlineAsm() && !(*call).isTailCall() &&
            !(*call).isConvergent() && !(*call).hasOperandBundles() && !(*call).doesNotReturn() &&
            !(*call).hasFnAttr(llvm::Attribute::ReturnsTwice) && (*call).doesNotThrow())
            return Op{&instruction,Kind::call};
    } else if (movable(instruction)) {
        return Op{&instruction,Kind::arithmetic,transform(instruction)};
    }
    return Op{&instruction};
}

// A pure value needed exclusively in one branch may be computed at
// that branch's entry. Require one incoming edge, no PHI use and no
// exceptional entry. No operation is introduced on an unobserved path.
void Windows::delay(llvm::BasicBlock& block) {
    pure_.clear();
    delayed_.clear();
    for (Instruction& op : block) {
        if (op.hasOneUse() && movable(op)) pure_.push_back(&op);
    }
    const llvm::BasicBlock& entry=(*block.getParent()).getEntryBlock();
    for (std::size_t k=pure_.size();k!=0U;--k) {
        Instruction& op=*pure_[k-1U];
        Instruction* user=llvm::dyn_cast<Instruction>(*op.user_begin());
        if (!user || llvm::isa<llvm::PHINode>(*user)) continue;
        llvm::BasicBlock* to=(*user).getParent();
        if (to==&block || to==&entry || (*to).isEHPad() || (*to).hasAddressTaken() ||
            (*to).getSinglePredecessor()!=&block) continue;
        const llvm::BasicBlock::iterator at=(*to).getFirstInsertionPt();
        if (at==(*to).end()) continue;
        delayed_.push_back(Delayed{&op,op.getNextNode()});
        op.moveBefore(*to,at);
    }
}

// Undo in the opposite order, when each recorded neighbour is back in place.
void Windows::restore() {
    for (std::size_t k=delayed_.size();k!=0U;--k) {
        const Delayed& item=delayed_[k-1U];
        (*item.instruction).moveBefore((*item.next).getIterator());
    }
}

void Windows::sink(llvm::Function& function,const llvm::DataLayout& layout,llvm::AAResults& aliases,
                   Sinking& totals) {
    const Budget limits=stx_priroda::budget(target);
    for (llvm::BasicBlock& block : function) {
        if (block.isEHPad() || block.hasAddressTaken()) continue;
#if LLVM_VERSION_MAJOR >= 23
        const llvm::CondBrInst* br=llvm::dyn_cast<llvm::CondBrInst>(block.getTerminator());
        if (!br) continue;
#else
        const llvm::BranchInst* br=llvm::dyn_cast<llvm::BranchInst>(block.getTerminator());
        if (!br || (*br).getNumSuccessors()!=2U) continue;
#endif
        ++totals.branches;
        delay(block);
        if (delayed_.empty()) continue;
        // The moves are already made. Price the result, take them back to
        // price the incoming code, and repeat them only if they win.
        const std::array<llvm::BasicBlock*,2> next{(*br).getSuccessor(0U),(*br).getSuccessor(1U)};
        std::array<bool,2> touched{};
        for (const Delayed& item : delayed_) {
            for (Index side=0U;side<next.size();++side)
                touched[side]=touched[side] || (*item.instruction).getParent()==next[side];
        }
        const stx_gate::Price shorter=measure(block,layout,aliases);
        std::array<stx_gate::Price,2> longer{};
        for (Index side=0U;side<next.size();++side) {
            if (touched[side]) longer[side]=measure(*next[side],layout,aliases);
        }
        restore();
        stx_gate::Decision decision{};
        decision.same_order=false;
        decision.before=measure(block,layout,aliases);
        decision.proposed=shorter;
        // The path that skips the work sees the first block alone. Each
        // path that reaches it pays for both blocks, one after the other.
        decision.movement=stx_gate::compare(decision.before,decision.proposed,limits,true);
        const stx_gate::Price intact=decision.before;
        for (Index side=0U;side<next.size();++side) {
            if (!touched[side]) continue;
            const stx_gate::Price old=measure(*next[side],layout,aliases);
            stx_gate::Price path=intact;
            join(path,old);
            stx_gate::Price changed=shorter;
            join(changed,longer[side]);
            const stx_gate::Movement here=stx_gate::compare(path,changed,limits,true);
            decision.movement.lower_rose|=here.lower_rose;
            decision.movement.upper_rose|=here.upper_rose;
            decision.movement.live_rose|=here.live_rose;
            decision.movement.lower_fell|=here.lower_fell;
            decision.movement.upper_fell|=here.upper_fell;
            decision.movement.live_fell|=here.live_fell;
            // The record shows every block involved, each of them once.
            join(decision.before,old);
            join(decision.proposed,longer[side]);
        }
        decision.verdict=stx_gate::judge(decision.movement);
        totals.gate.note(decision);
        if (decision.verdict!=stx_gate::Verdict::improved) continue;
        delay(block);
        totals.delayed+=delayed_.size();
        ++totals.blocks;
    }
}

void Windows::partition(const std::span<Op> block,const Phase phase) {
    jobs_.clear();
    owner_.resize(block.size());
    Index calls=0U;
    for (Index k=0U;k<block.size();++k) {
        if (k && phase==Phase::anchors && chain(block[k-1U],block[k])) {
            jobs_.back().last=k+1U;
        } else {
            jobs_.push_back(Group{k,k+1U,calls});
        }
        owner_[k]=static_cast<Index>(jobs_.size()-1U);
        calls+=static_cast<Index>(block[k].kind==Kind::call);
    }
    planner_.begin(target,static_cast<Index>(jobs_.size()));
    for (Index j=0U;j<jobs_.size();++j) {
        const Group& group=jobs_[j];
        Service combined=block[group.first].service;
        for (Index k=group.first+1U;k<group.last;++k) {
            const Service& s=block[k].service;
            combined.minimum+=s.minimum;
            combined.demand=std::max(combined.demand,s.demand);
            if (s.lane==Lane::product) combined.lane=Lane::product;
        }
        planner_.service(Site{j})=combined;
        const Op& head=block[group.first];
        if (head.kind==Kind::call) planner_.drain(Site{j});
        if (!head.bounded) planner_.unbounded();
    }
}

void Windows::edge(const Index from,const Index to) {
    if (from==absent || from==to) return;
    if (!planner_.require(Site{from},Site{to},true)) llvm::report_fatal_error("invalid region edge");
}

// Something outside the window may still read this value afterwards. A
// reader that in fact came earlier only adds the same slot to every order.
bool Windows::escapes(const Value& value) const {
    for (const llvm::User* user : value.users()) {
        if (!positions_.contains(user)) return true;
    }
    return false;
}

void Windows::values(const std::span<Op> block,const Index operands) {
    stx_priroda::dispatch::Residency& ledger=planner_.values();
    const Index n=static_cast<Index>(jobs_.size());
    definitions_.clear();
    positions_.clear();
    ledger.reset(target,n,operands+static_cast<Index>(block.size()));
    for (Index i=0;i<block.size();++i) {
        const Instruction& op=*block[i].instruction;
        positions_.try_emplace(&op,i);
        if ((*op.getType()).isVoidTy()) continue;
        const Index job=owner_[i];
        const Version value=ledger.define(Site{job},bank(op));
        definitions_.try_emplace(&op,Identity{job,value});
    }
    for (Index i=0;i<block.size();++i) {
        const Instruction& op=*block[i].instruction;
        const Index job=owner_[i];
        for (const llvm::Use& arg : op.operands()) {
            const Value* value=arg.get();
            if (!llvm::isa<Instruction,llvm::Argument>(value)) continue;
            llvm::DenseMap<const Value*,Identity>::iterator it=definitions_.find(value);
            if (it==definitions_.end()) {
                const Version id=ledger.incoming(bank(*value));
                if (escapes(*value)) ledger.retain(id);
                it=definitions_.try_emplace(value,Identity{absent,id}).first;
            }
            const Identity ref=(*it).second;
            if (ref.group==job) continue;
            edge(ref.group,job);
            ledger.read(Site{job},ref.value);
        }
        if (!(*op.getType()).isVoidTy() && escapes(op)) ledger.retain(definitions_.lookup(&op).value);
    }
}

// Everything so far stays before this access, and everything later stays
// after it.
void Windows::wall(const Index job,Cost& kept) {
    for (const Access& earlier : accesses_) edge(earlier.job,job);
    kept+=accesses_.size();
    accesses_.clear();
}

// All queries for the window finish here, before anything in it moves.
void Windows::index(const std::span<Op> block,const Index operands,llvm::AAResults& aliases,Memory& totals) {
    values(block,operands);
    accesses_.clear();
    llvm::BatchAAResults proofs(aliases);
    Index barrier=absent;
    bool called=false;
    for (Index i=0;i<block.size();++i) {
        const Op& item=block[i];
        const Index job=owner_[i];
        if (item.kind==Kind::arithmetic) continue;
        if (barrier!=absent) {
            edge(barrier,job);
            totals.kept_call+=static_cast<Cost>(called);
            totals.kept_limit+=static_cast<Cost>(!called);
        }
        const bool call=item.kind==Kind::call;
        if (call || accesses_.size()==alias_limit) {
            wall(job,call?totals.kept_call:totals.kept_limit);
            barrier=job;
            called=call;
            continue;
        }
        const Access here{llvm::MemoryLocation::get(item.instruction),job,item.kind==Kind::store};
        for (const Access& earlier : accesses_) {
            // Two ordinary reads never constrain each other.
            if (!earlier.writes && !here.writes) continue;
            const llvm::AliasResult answer=proofs.alias(earlier.where,here.where);
            if (answer==llvm::AliasResult::NoAlias) {
                ++totals.cleared;
                totals.cleared_by_type+=static_cast<Cost>(typed(proofs,earlier.where,here.where));
                continue;
            }
            const bool must=answer==llvm::AliasResult::MustAlias;
            totals.kept_must+=static_cast<Cost>(must);
            totals.kept_may+=static_cast<Cost>(!must);
            edge(earlier.job,job);
        }
        accesses_.push_back(here);
    }
}

// What the block costs in its present order. Fixed operations and calls
// are the same before and after, so only the windows between them count.
stx_gate::Price Windows::measure(llvm::BasicBlock& block,const llvm::DataLayout& layout,
                                 llvm::AAResults& aliases) {
    scratch_.clear();
    for (Instruction& op : block) scratch_.push_back(describe(op,layout));
    stx_gate::Price total{};
    const std::span<Op> items=scratch_;
    Index left=0U;
    Cost operands=0U;
    Memory unused{};
    for (Index i=0U;i<items.size();++i) {
        const Kind kind=items[i].kind;
        if (kind!=Kind::fixed && kind!=Kind::call) {
            operands+=(*items[i].instruction).getNumOperands();
            continue;
        }
        const Index first=left;
        const Index length=i-left;
        const Cost names=operands;
        left=i+1U;
        operands=0U;
        if (!length || !admissible(length,names)) continue;
        const std::span<Op> window=items.subspan(first,length);
        partition(window,Phase::stalls);
        index(window,static_cast<Index>(names),aliases,unused);
        join(total,planner_.incoming());
    }
    return total;
}

void Windows::commit(const std::span<Op> block,Instruction& end,Metrics& totals) {
    sorted_.clear();
    Index calls=0U;
    Index moved=0U;
    for (const Index index : planner_.route()) {
        const Group& group=jobs_[index];
        for (Index p=group.first;p<group.last;++p) {
            const Op& op=block[p];
            if (p!=sorted_.size()) {
                ++moved;
                totals.moved_calls+=static_cast<Cost>(op.kind==Kind::call);
            }
            totals.across_calls+=static_cast<Cost>(calls!=group.calls);
            calls+=static_cast<Index>(op.kind==Kind::call);
            sorted_.push_back(op);
        }
    }
    if (!moved) return;
    ++totals.changed;
    totals.displaced+=moved;
    Instruction* next=&end;
    for (std::size_t j=sorted_.size();j!=0U;--j) {
        Instruction& op=*sorted_[j-1U].instruction;
        if (op.getNextNode()!=next) op.moveBefore((*next).getIterator());
        next=&op;
    }
    std::copy(sorted_.begin(),sorted_.end(),block.begin());
}

Exposure Windows::run(const std::span<Op> block,const Phase phase,llvm::AAResults& aliases,
                      const Visits visits,Metrics& totals) {
    Exposure result{};
    Index left=0U;
    for (Index i=0;i<block.size();++i) {
        const Kind kind=block[i].kind;
        if (kind!=Kind::fixed && !(phase==Phase::stalls && kind==Kind::call)) continue;
        classify(*block[i].instruction,totals.memory);
        const Index length=i-left;
        const std::span<Op> window=block.subspan(left,length);
        left=i+1U;
        if (!length) continue;
        Cost operands=0U;
        bool call=false;
        for (const Op& op : window) {
            operands+=(*op.instruction).getNumOperands();
            call|=op.kind==Kind::call;
        }
        if (phase==Phase::anchors && !call) continue;
        if (length==1U) {
            const Service& only=window.front().service;
            const Dates cost{only.minimum,Tick{only.minimum}+only.padding};
            totals.gate.note_single(cost);
            result.fast+=cost.minimum;
            result.padded+=cost.padded;
            continue;
        }
        if (!admissible(length,operands)) {
            ++totals.capped;
            continue;
        }
        partition(window,phase);
        index(window,static_cast<Index>(operands),aliases,totals.memory);
        const stx_gate::Decision decision=planner_.settle();
        const bool won=decision.verdict==stx_gate::Verdict::improved;
        const stx_gate::Price& kept=won?decision.proposed:decision.before;
        const Budget limits=stx_priroda::budget(target);
        const bool pressure=kept.peak.integer>limits.integer_values ||
                            kept.peak.vector>limits.vector_values;
        totals.gate.note(decision);
        weigh(totals.weighted.before,decision.before.finish,visits);
        weigh(totals.weighted.proposed,decision.proposed.finish,visits);
        weigh(totals.weighted.committed,kept.finish,visits);
        totals.sites+=length;
        totals.groups+=jobs_.size();
        totals.choices+=decision.choices;
        totals.constrained+=static_cast<Cost>(pressure);
        result.fast+=kept.finish.minimum;
        result.padded+=kept.finish.padded;
        result.pressure=std::max(result.pressure,static_cast<Index>(pressure));
        for (const Op& op : window) result.downstream=std::max(result.downstream,op.service.demand);
        if (won) commit(window,*block[i].instruction,totals);
    }
    return result;
}
} // namespace stx_boot
