#include "binder.hpp"
#include <stx_priroda/dispatch.hpp>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/ErrorHandling.h>

namespace stx_boot {
namespace {
using namespace stx_priroda::dispatch;
using llvm::Instruction;
using llvm::Value;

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

// Whether the proof of independence rests on the access types alone.
[[nodiscard]] bool typed(llvm::BatchAAResults& proofs,llvm::MemoryLocation first,llvm::MemoryLocation second) {
    if (!first.AATags.TBAA || !second.AATags.TBAA) return false;
    first.AATags.TBAA=nullptr;
    second.AATags.TBAA=nullptr;
    const bool needed=proofs.alias(first,second)!=llvm::AliasResult::NoAlias;
    return needed;
}
} // namespace

bool admissible(const Cost length,const Cost operands) {
    const bool fits=length<=stx_priroda::maximum_sites && operands+2U*length<=stx_priroda::maximum_operands &&
                    operands+2U*length<=edge_limit;
    return fits;
}

void classify(const Instruction& op,Memory& totals) {
    if (!op.mayReadOrWriteMemory()) return;
    if (llvm::isa<llvm::CallBase>(op) && !llvm::isa<llvm::IntrinsicInst>(op)) ++totals.fence_call;
    else if (op.isVolatile() || op.isAtomic()) ++totals.fence_ordered;
    else if (llvm::isa<llvm::LoadInst,llvm::StoreInst>(op)) ++totals.fence_unsized;
    else ++totals.fence_effect;
}

bool emits(const Instruction& op) {
    if (llvm::isa<llvm::PHINode>(op)) return false;
    const llvm::IntrinsicInst* builtin=llvm::dyn_cast<llvm::IntrinsicInst>(&op);
    return !builtin || !(*builtin).isAssumeLikeIntrinsic();
}

bool branches(const Instruction& end) {
#if LLVM_VERSION_MAJOR >= 23
    const bool plain=llvm::isa<llvm::CondBrInst,llvm::UncondBrInst,llvm::SwitchInst>(end);
#else
    const bool plain=llvm::isa<llvm::BranchInst,llvm::SwitchInst>(end);
#endif
    return plain;
}

bool enterable(const llvm::BasicBlock& block) {
    const bool ordinary=!block.isEHPad() && !block.hasAddressTaken();
    return ordinary;
}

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

const Value* original(const Value* value) {
    // Unreachable code may feed such names to each other in a circle. The
    // limit then leaves a name in place, which is always correct.
    for (Index k=0U;k<64U;++k) {
        const llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(value);
        if (!phi || (*phi).getNumIncomingValues()!=1U) return value;
        value=(*phi).getIncomingValue(0U);
    }
    return value;
}

void Binder::edge(stx_gate::Planner& planner,const Index from,const Index to) const {
    if (from==absent || from==to) return;
    if (!planner.require(Site{from},Site{to},true)) llvm::report_fatal_error("invalid region edge");
}

// Something outside the window may still read this value afterwards. A
// reader that in fact came earlier only adds the same slot to every order.
bool Binder::escapes(const Value& value) {
    names_.assign(1U,&value);
    for (std::size_t k=0U;k<names_.size();++k) {
        for (const llvm::User* user : (*names_[k]).users()) {
            if (positions_.contains(user)) continue;
            const llvm::PHINode* phi=llvm::dyn_cast<llvm::PHINode>(user);
            if (!phi || (*phi).getNumIncomingValues()!=1U || names_.size()>=64U) return true;
            names_.push_back(phi);
        }
    }
    return false;
}

void Binder::values(const std::span<const Op> window,const std::span<const Index> owner,
                    stx_gate::Planner& planner) {
    definitions_.clear();
    positions_.clear();
    for (Index i=0;i<window.size();++i) {
        const Instruction& op=*window[i].instruction;
        positions_.try_emplace(&op,i);
        if ((*op.getType()).isVoidTy()) continue;
        const Index job=owner[i];
        const Version value=planner.define(Site{job},bank(op));
        definitions_.try_emplace(&op,Identity{job,value});
    }
    for (Index i=0;i<window.size();++i) {
        const Instruction& op=*window[i].instruction;
        const Index job=owner[i];
        for (const llvm::Use& arg : op.operands()) {
            const Value* value=original(arg.get());
            if (!llvm::isa<Instruction,llvm::Argument>(value)) continue;
            llvm::DenseMap<const Value*,Identity>::iterator it=definitions_.find(value);
            if (it==definitions_.end()) {
                const Version id=planner.incoming(bank(*value));
                if (escapes(*value)) planner.retain(id);
                it=definitions_.try_emplace(value,Identity{absent,id}).first;
            }
            const Identity ref=(*it).second;
            if (ref.group==job) continue;
            edge(planner,ref.group,job);
            planner.read(Site{job},ref.value);
        }
        if (!(*op.getType()).isVoidTy() && escapes(op)) planner.retain(definitions_.lookup(&op).value);
    }
}

// Everything so far stays before this access, and everything later stays
// after it.
void Binder::wall(stx_gate::Planner& planner,const Index job,Cost& kept) {
    for (const Access& earlier : accesses_) edge(planner,earlier.job,job);
    kept+=accesses_.size();
    accesses_.clear();
}

// All queries for the window finish here, before anything in it moves.
void Binder::memory(const std::span<const Op> window,const std::span<const Index> owner,
                    llvm::AAResults& aliases,Memory& totals,stx_gate::Planner& planner) {
    accesses_.clear();
    llvm::BatchAAResults proofs(aliases);
    Index barrier=absent;
    bool called=false;
    for (Index i=0;i<window.size();++i) {
        const Op& item=window[i];
        const Index job=owner[i];
        if (item.kind==Kind::arithmetic || item.kind==Kind::branch) continue;
        if (barrier!=absent) {
            edge(planner,barrier,job);
            totals.kept_call+=static_cast<Cost>(called);
            totals.kept_limit+=static_cast<Cost>(!called);
        }
        const bool call=item.kind==Kind::call;
        if (call || accesses_.size()==alias_limit) {
            wall(planner,job,call?totals.kept_call:totals.kept_limit);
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
            edge(planner,earlier.job,job);
        }
        accesses_.push_back(here);
    }
}

void Binder::bind(const std::span<const Op> window,const std::span<const Index> owner,
                  llvm::AAResults& aliases,Memory& totals,stx_gate::Planner& planner) {
    values(window,owner,planner);
    memory(window,owner,aliases,totals,planner);
}
} // namespace stx_boot
