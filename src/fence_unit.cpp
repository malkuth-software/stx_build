#include "fence_unit.hpp"
#include <llvm/Analysis/MemoryLocation.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/InlineAsm.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace stx_fences {
namespace {
using namespace llvm;
constexpr std::size_t unit_limit=65536U;
constexpr std::size_t effect_limit=1536U;

// The register banks and services are those of stx-flow, so that today's
// price is the published price.
[[nodiscard]] Bank bank(const llvm::Value& value,const DataLayout& layout) {
    llvm::Type& type=*value.getType();
    if (type.isVoidTy()) return Bank::none;
    if (!type.isSized()) return Bank::unknown;
    const TypeSize width=layout.getTypeSizeInBits(&type);
    if (width.isScalable()) return Bank::unknown;
    const std::uint64_t bits=width.getFixedValue();
    if (bits<=64U && (type.isIntegerTy() || type.isPointerTy())) return Bank::integer;
    if (bits<=128U && (type.isVectorTy() || type.isFloatingPointTy())) return Bank::vector;
    return Bank::unknown;
}

[[nodiscard]] bool bookkeeping(const IntrinsicInst& call) {
    switch (call.getIntrinsicID()) {
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::invariant_start:
    case Intrinsic::invariant_end:
    case Intrinsic::experimental_noalias_scope_decl:
    case Intrinsic::sideeffect:
    case Intrinsic::donothing:
    case Intrinsic::pseudoprobe:
    case Intrinsic::var_annotation:
        return true;
    default:
        return false;
    }
}

void describe_call(const CallBase& call,const Callees& callees,Item& item) {
    item.kind=Kind::ordered;
    const CallInst* plain=dyn_cast<CallInst>(&call);
    if (plain==nullptr) return;
    if (const IntrinsicInst* builtin=dyn_cast<IntrinsicInst>(&call)) {
        if (isa<AssumeInst>(*builtin)) {
            item.kind=Kind::note;
            item.assume=true;
            item.charge=0U;
            return;
        }
        if (!(*builtin).mayReadOrWriteMemory() && !(*builtin).mayHaveSideEffects()) {
            item.kind=Kind::arithmetic;
            return;
        }
        if (bookkeeping(*builtin)) {
            item.kind=Kind::note;
            return;
        }
    }
    const Function* target=call.getCalledFunction();
    item.movable_today=target!=nullptr && !(*target).isIntrinsic() && !call.isConvergent() &&
        !call.cannotDuplicate() && !call.hasOperandBundles() && !(*plain).isMustTailCall() &&
        call.doesNotThrow() && !(*plain).canReturnTwice() && !call.doesNotReturn();
    if (call.isInlineAsm() || call.isConvergent() || call.hasOperandBundles() || (*plain).isMustTailCall() ||
        (*plain).canReturnTwice() || call.doesNotReturn()) return;
    if (const MemIntrinsic* transfer=dyn_cast<MemIntrinsic>(&call)) {
        if ((*transfer).isVolatile()) return;
    }
    item.kind=Kind::call;
    item.releasable=true;
    item.reads_memory=!call.onlyWritesMemory() && !call.doesNotAccessMemory();
    item.writes_memory=!call.onlyReadsMemory();
    const Facts* facts=callees.find(call);
    if (facts!=nullptr) {
        item.known=true;
        item.callee=*facts;
    }
}

[[nodiscard]] Item describe(const Instruction& inst,const Callees& callees,const DataLayout& layout) {
    Item item{};
    item.source=&inst;
    item.bank=bank(inst,layout);
    item.returns=isGuaranteedToTransferExecutionToSuccessor(&inst);
    if (const LoadInst* load=dyn_cast<LoadInst>(&inst)) {
        item.kind=(*load).isSimple() ? Kind::load : Kind::ordered;
        if (item.kind==Kind::load) {
            item.lane=Lane::memory;
            item.charge=8U;
            item.reads_memory=true;
            item.guarded=!isSafeToSpeculativelyExecute(&inst,&*(*inst.getParent()).getFirstNonPHIIt());
        }
    } else if (const StoreInst* store=dyn_cast<StoreInst>(&inst)) {
        item.kind=(*store).isSimple() ? Kind::store : Kind::ordered;
        if (item.kind==Kind::store) {
            item.lane=Lane::memory;
            item.charge=2U;
            item.writes_memory=true;
            item.guarded=true;
        }
    } else if (const CallBase* call=dyn_cast<CallBase>(&inst)) {
        describe_call(*call,callees,item);
        item.guarded=!isSafeToSpeculativelyExecute(&inst);
    } else if (inst.isTerminator()) {
        item.kind=Kind::terminator;
    } else if (inst.mayReadOrWriteMemory() || inst.mayHaveSideEffects()) {
        item.kind=Kind::ordered;
    } else {
        item.guarded=!isSafeToSpeculativelyExecute(&inst);
        switch (inst.getOpcode()) {
        case Instruction::Mul:
        case Instruction::FMul:
            item.lane=Lane::product;
            item.charge=3U;
            break;
        case Instruction::UDiv:
        case Instruction::SDiv:
        case Instruction::FDiv:
        case Instruction::URem:
        case Instruction::SRem:
        case Instruction::FRem:
            item.lane=Lane::product;
            item.charge=12U;
            break;
        default:
            break;
        }
    }
    return item;
}

[[nodiscard]] bool division(const Item& item) {
    const bool result=item.lane==Lane::product && item.charge==12U;
    return result;
}

// Inside a trace a merge has one known predecessor, so its PHI is a name for
// the value that arrives along the trace.
class Names final {
public:
    explicit Names(const std::vector<const BasicBlock*>& blocks) : blocks_(blocks) {
        for (std::size_t k=0U;k<blocks.size();++k) home_.emplace(blocks[k],static_cast<Index>(k));
    }
    [[nodiscard]] const llvm::Value* resolve(const llvm::Value* value) const {
        for (std::size_t step=0U;step<=blocks_.size();++step) {
            const PHINode* phi=dyn_cast<PHINode>(value);
            if (phi==nullptr) return value;
            const Index at=home((*phi).getParent());
            if (at==none || at==0U) return value;
            value=(*phi).getIncomingValueForBlock(blocks_[at-1U]);
        }
        throw std::logic_error("PHI cycle inside a trace");
    }
    [[nodiscard]] Index home(const BasicBlock* block) const {
        const std::unordered_map<const BasicBlock*,Index>::const_iterator found=home_.find(block);
        if (found==home_.end()) return none;
        return (*found).second;
    }
private:
    const std::vector<const BasicBlock*>& blocks_;
    std::unordered_map<const BasicBlock*,Index> home_{};
};

[[nodiscard]] bool used_outside(const Instruction& inst,const Names& names) {
    for (const User* user : inst.users()) {
        const Instruction& reader=*cast<Instruction>(user);
        const Index at=names.home(reader.getParent());
        if (at==none || (isa<PHINode>(reader) && at==0U)) return true;
    }
    return false;
}

[[nodiscard]] Relation between(const Item& a,const Item& b,BatchAAResults& aliases) {
    if (a.kind!=Kind::call && b.kind!=Kind::call) {
        const MemoryLocation first=MemoryLocation::get(a.source);
        const MemoryLocation second=MemoryLocation::get(b.source);
        const AliasResult answer=aliases.alias(first,second);
        if (answer==AliasResult::NoAlias) return Relation::apart;
        if (answer==AliasResult::MayAlias) return Relation::may;
        return Relation::same;
    }
    const Item& call=a.kind==Kind::call ? a : b;
    const Item& access=a.kind==Kind::call ? b : a;
    const MemoryLocation where=MemoryLocation::get(access.source);
    const ModRefInfo effect=aliases.getModRefInfo(cast<CallBase>(call.source),where);
    const bool conflict=access.kind==Kind::store ? isModOrRefSet(effect) : isModSet(effect);
    return conflict ? Relation::may : Relation::apart;
}

[[nodiscard]] bool access(const Item& item) {
    const bool result=item.kind==Kind::load || item.kind==Kind::store;
    return result;
}
} // namespace

const Facts* Callees::find(const CallBase& call) const {
    const Function* target=call.getCalledFunction();
    if (target==nullptr || (*target).isIntrinsic() || (*target).getFunctionType()!=call.getFunctionType()) return nullptr;
    if ((*target).hasLocalLinkage() || !complete) {
        if ((*target).isInterposable()) return nullptr;
        const std::unordered_map<const Function*,Facts>::const_iterator found=local.find(target);
        if (found==local.end()) return nullptr;
        return &(*found).second;
    }
    const std::map<std::string,Facts>::const_iterator found=program.find((*target).getName().str());
    if (found==program.end()) return nullptr;
    return &(*found).second;
}

Relation Unit::relation(const Index a,const Index b) const {
    if (!related || slot[a]==none || slot[b]==none) return Relation::may;
    const std::size_t row=std::max(slot[a],slot[b]);
    const std::size_t column=std::min(slot[a],slot[b]);
    return relations[row*effects+column];
}

Unit lower(std::vector<const BasicBlock*> blocks,std::vector<Tick> leave,const Callees& callees) {
    if (blocks.empty() || blocks.size()!=leave.size()) throw std::invalid_argument("trace shape");
    Unit unit{};
    unit.blocks=std::move(blocks);
    unit.leave=std::move(leave);
    const Names names(unit.blocks);
    const DataLayout& layout=(*(*unit.blocks.front()).getModule()).getDataLayout();
    std::unordered_map<const llvm::Value*,Index> inputs{};
    std::unordered_map<const llvm::Value*,Index> produced{};
    for (std::size_t home=0U;home<unit.blocks.size();++home) {
        for (const Instruction& inst : *unit.blocks[home]) {
            if (isa<PHINode>(inst)) continue;
            if (unit.items.size()>=unit_limit) throw std::length_error("trace is too large");
            produced.emplace(&inst,static_cast<Index>(unit.items.size()));
            unit.items.push_back(describe(inst,callees,layout));
            unit.items.back().home=static_cast<Index>(home);
        }
    }
    for (const Item& item : unit.items) {
        for (const Use& use : (*item.source).operands()) {
            const llvm::Value* value=names.resolve(use.get());
            if (!isa<Argument,Instruction>(value) || produced.contains(value)) continue;
            const Index id=static_cast<Index>(unit.inputs.size());
            if (inputs.emplace(value,id).second) unit.inputs.push_back(bank(*value,layout));
        }
    }
    const Index first=static_cast<Index>(unit.inputs.size());
    unit.exported.assign(unit.inputs.size()+unit.items.size(),0U);
    for (Item& item : unit.items) {
        for (const Use& use : (*item.source).operands()) {
            const llvm::Value* value=names.resolve(use.get());
            if (!isa<Argument,Instruction>(value)) continue;
            const std::unordered_map<const llvm::Value*,Index>::const_iterator own=produced.find(value);
            const Index id=own==produced.end() ? inputs.at(value) : first+(*own).second;
            if (std::find(item.reads.begin(),item.reads.end(),id)==item.reads.end()) item.reads.push_back(id);
        }
    }
    for (const BasicBlock* block : unit.blocks) {
        for (const Instruction& inst : *block) {
            if ((*inst.getType()).isVoidTy() || !used_outside(inst,names)) continue;
            const llvm::Value* value=names.resolve(&inst);
            const std::unordered_map<const llvm::Value*,Index>::const_iterator own=produced.find(value);
            if (own!=produced.end()) unit.exported[first+(*own).second]=1U;
            else if (inputs.contains(value)) unit.exported[inputs.at(value)]=1U;
        }
    }
    return unit;
}

void relate(Unit& unit,const Analyses& analyses) {
    unit.slot.assign(unit.items.size(),none);
    unit.effects=0U;
    for (std::size_t k=0U;k<unit.items.size();++k) {
        if (!access(unit.items[k]) && unit.items[k].kind!=Kind::call) continue;
        unit.slot[k]=unit.effects;
        ++unit.effects;
    }
    if (unit.effects>effect_limit) return;
    const std::size_t width=unit.effects;
    unit.relations.assign(width*width,Relation::may);
    BatchAAResults aliases(analyses.aliases);
    std::vector<Index> earlier{};
    for (std::size_t k=0U;k<unit.items.size();++k) {
        const Item& later=unit.items[k];
        // No order crosses a fixed effect, so no pair does either. Lifetime
        // markers are not fixed in every release.
        if (later.kind==Kind::ordered) earlier.clear();
        if (unit.slot[k]==none) continue;
        for (const Index before : earlier) {
            const Item& first=unit.items[before];
            if (first.kind==Kind::load && later.kind==Kind::load) continue;
            if (first.kind==Kind::call && later.kind==Kind::call) continue;
            const std::size_t at=std::size_t{unit.slot[k]}*width+unit.slot[before];
            unit.relations[at]=between(first,later,aliases);
        }
        earlier.push_back(static_cast<Index>(k));
    }
    unit.related=true;
}

void speculate(Unit& unit,const Analyses& analyses) {
    for (Item& item : unit.items) {
        item.rise=item.home;
        item.rise_if_valid=item.home;
        if (item.kind==Kind::arithmetic && !item.guarded) {
            item.rise=0U;
            item.rise_if_valid=0U;
        }
        if (item.kind!=Kind::load) continue;
        item.rise_if_valid=0U;
        while (item.rise!=0U) {
            const Instruction* branch=(*unit.blocks[item.rise-1U]).getTerminator();
            if (!isSafeToSpeculativelyExecute(item.source,branch,&analyses.assumptions,
                                              &analyses.dominators)) break;
            --item.rise;
        }
    }
}

bool released(const Item& item,const Index position,const Release& release) {
    if (release.only!=none && release.only!=position) return false;
    if (item.kind==Kind::note) return release.notes;
    if (item.kind!=Kind::call || !item.releasable) return false;
    return item.known ? release.known_calls : release.unknown_calls;
}

namespace {
// Builds the edges one item at a time. Lists restart at a fixed drain.
class Builder final {
public:
    Builder(const Unit& unit,const Release& release,Graph& graph) :
        unit_(unit),release_(release),graph_(graph),
        memory_(unit.related ? release.memory : Memory::today) {}

    void add(const Index at) {
        const Item& item=unit_.items[at];
        const Node& node=graph_.nodes[at];
        const Index inputs=static_cast<Index>(unit_.inputs.size());
        if (!node.absent) {
            for (const Index value : item.reads) {
                graph_.reads.push_back(value);
                if (value>=inputs) edge(value-inputs,at,true);
            }
        }
        graph_.reads_end.push_back(static_cast<Index>(graph_.reads.size()));
        if (node.absent) return;
        control(at,item);
        if (node.fixed) {
            if (node.drain) restart();
            return;
        }
        if (at==release_.removed) return;
        if (node.drain) drained_call(at);
        else if (item.kind==Kind::call) call(at);
        else ordinary(at,item);
    }
private:
    const Unit& unit_;
    const Release& release_;
    Graph& graph_;
    const Memory memory_;
    std::vector<Index> accesses_{};
    std::vector<Index> calls_{};
    std::vector<Index> effects_{};
    std::vector<Index> loads_{};
    std::vector<Index> branches_{};
    Index last_store_{none};
    Index last_drained_{none};

    void edge(const Index from,const Index to,const bool wait) {
        graph_.edges.push_back(Edge{from,to,wait});
    }

    void restart() {
        accesses_.clear();
        calls_.clear();
        effects_.clear();
        loads_.clear();
        last_store_=none;
        last_drained_=none;
    }

    // Work may rise through a branch when LLVM allows it. It never sinks.
    void control(const Index at,const Item& item) {
        if (item.kind==Kind::terminator) {
            if (item.home!=0U) edge(branches_[item.home-1U],at,true);
            const std::size_t first=home_start_;
            for (std::size_t k=first;k<at;++k) {
                if (!graph_.nodes[k].absent) edge(static_cast<Index>(k),at,false);
            }
            branches_.push_back(at);
            home_start_=at+1U;
            return;
        }
        const bool valid=release_.valid_loads && (release_.only==none || release_.only==at);
        const Index rise=valid ? item.rise_if_valid : item.rise;
        if (item.home!=0U && rise!=0U) edge(branches_[rise-1U],at,true);
    }

    [[nodiscard]] bool applies(const Index earlier,const Index later) const {
        if (release_.only==none || release_.only==later) return true;
        const bool result=release_.only==earlier && unit_.items[earlier].kind==Kind::call;
        return result;
    }

    [[nodiscard]] bool conflict(const Index earlier,const Index later) const {
        const Item& a=unit_.items[earlier];
        const Item& b=unit_.items[later];
        if (!a.writes_memory && !b.writes_memory) return false;
        if (!(a.reads_memory || a.writes_memory) || !(b.reads_memory || b.writes_memory)) return false;
        if (memory_==Memory::today || !applies(earlier,later)) return true;
        const bool with_call=a.kind==Kind::call || b.kind==Kind::call;
        if (memory_==Memory::ignored) return !with_call;
        const Relation relation=unit_.relation(earlier,later);
        if (relation==Relation::apart) return false;
        return memory_==Memory::proved || with_call || relation==Relation::same;
    }

    // A call that still drains passes independent arithmetic only.
    void drained_call(const Index at) {
        if (last_drained_!=none) edge(last_drained_,at,false);
        for (const Index before : effects_) edge(before,at,false);
        effects_.clear();
        last_drained_=at;
        effects_.push_back(at);
    }

    void effect(const Index at) {
        if (last_drained_!=none) edge(last_drained_,at,false);
        effects_.push_back(at);
    }

    void call(const Index at) {
        const Item& item=unit_.items[at];
        // One callee runs at a time and their order never changes.
        if (!calls_.empty()) edge(calls_.back(),at,true);
        for (const Index before : accesses_) {
            const bool wait=conflict(before,at);
            const bool stays=unit_.items[before].kind==Kind::store && !item.returns;
            if (wait || stays) edge(before,at,wait);
        }
        effect(at);
        calls_.push_back(at);
    }

    void ordinary(const Index at,const Item& item) {
        for (const Index before : calls_) {
            const bool touches=access(item);
            const bool wait=touches && conflict(before,at);
            const bool stays=!unit_.items[before].returns && item.guarded;
            if (wait || stays) edge(before,at,wait);
        }
        if (!access(item)) {
            if (division(item)) effect(at);
            return;
        }
        effect(at);
        if (memory_==Memory::today) {
            if (last_store_!=none) edge(last_store_,at,true);
            if (item.kind==Kind::store) {
                for (const Index load : loads_) edge(load,at,true);
                loads_.clear();
                last_store_=at;
            } else {
                loads_.push_back(at);
            }
        } else {
            for (const Index before : accesses_) {
                if (conflict(before,at)) edge(before,at,true);
            }
        }
        accesses_.push_back(at);
    }

    std::size_t home_start_{};
};

[[nodiscard]] Node node_of(const Item& item,const Index at,const Unit& unit,const Release& release,
                           const stx_priroda::Budget limits) {
    Node node{};
    node.lane=item.lane;
    node.result=item.bank;
    node.charge=item.charge;
    node.longest=item.charge;
    node.home=item.home;
    const bool open=released(item,at,release);
    switch (item.kind) {
    case Kind::note:
        node.absent=open;
        node.fixed=!open;
        node.drain=!open && !item.assume;
        node.issues=node.drain;
        break;
    case Kind::ordered:
        node.fixed=true;
        node.drain=true;
        break;
    case Kind::call:
        node.drain=!open;
        node.fixed=!open && !item.movable_today;
        if (open && item.known) {
            node.child=release.branches ? item.callee.any : item.callee.blocks;
            node.longest_child=std::max(item.callee.longest,node.child);
            node.busy=item.callee.issues/limits.issue;
            node.charge+=node.child;
            node.longest+=node.longest_child;
        }
        break;
    case Kind::terminator:
        node.gate=true;
        node.fixed=std::size_t{item.home}+1U==unit.blocks.size();
        break;
    default:
        break;
    }
    if (at==release.removed) {
        node.charge=0U;
        node.longest=0U;
        node.issues=false;
        node.lane=Lane::ordinary;
    }
    return node;
}
} // namespace

Graph build(const Unit& unit,const Release& release,const stx_priroda::Architecture arch) {
    Graph graph{};
    const stx_priroda::Budget limits=stx_priroda::budget(arch);
    graph.inputs=unit.inputs;
    graph.exported=unit.exported;
    graph.leave=unit.leave;
    bool complete=true;
    bool wider=false;
    graph.nodes.reserve(unit.items.size());
    for (std::size_t k=0U;k<unit.items.size();++k) {
        const Item& item=unit.items[k];
        const Index at=static_cast<Index>(k);
        graph.nodes.push_back(node_of(item,at,unit,release,limits));
        wider=wider || graph.nodes.back().longest!=graph.nodes.back().charge;
        if (item.kind==Kind::ordered) complete=false;
        if (item.kind==Kind::call && !(item.known && item.callee.longest!=0U && released(item,at,release)))
            complete=false;
    }
    graph.bounded=complete && wider;
    Builder builder(unit,release,graph);
    for (std::size_t k=0U;k<unit.items.size();++k) builder.add(static_cast<Index>(k));
    graph.seal();
    return graph;
}

// The published hierarchy prices the same block from this tape.
stx_priroda::Tape tape(const Unit& unit) {
    if (unit.blocks.size()!=1U) throw std::invalid_argument("the published model prices one block");
    stx_priroda::Tape result{};
    result.parameters=unit.inputs;
    std::vector<stx_priroda::Value> inputs{};
    for (const Item& item : unit.items) {
        stx_priroda::Kind kind=stx_priroda::Kind::compute;
        switch (item.kind) {
        case Kind::load: kind=stx_priroda::Kind::load; break;
        case Kind::store: kind=stx_priroda::Kind::store; break;
        case Kind::terminator: kind=stx_priroda::Kind::branch; break;
        case Kind::ordered: kind=stx_priroda::Kind::opaque; break;
        case Kind::note: kind=item.assume ? stx_priroda::Kind::marker : stx_priroda::Kind::opaque; break;
        case Kind::call:
            kind=item.movable_today ? stx_priroda::Kind::external_call : stx_priroda::Kind::opaque;
            break;
        case Kind::arithmetic:
            if (division(item)) kind=stx_priroda::Kind::divide;
            else if (item.lane==Lane::product) kind=stx_priroda::Kind::multiply;
            else if (isa<SelectInst>(item.source)) kind=stx_priroda::Kind::decision;
            break;
        default: throw std::logic_error("unknown item");
        }
        inputs.clear();
        for (const Index value : item.reads) inputs.push_back(stx_priroda::Value{value});
        static_cast<void>(result.append(kind,item.bank,item.charge,inputs));
    }
    // One last marker keeps the values used elsewhere, as stx-flow writes it.
    inputs.clear();
    for (std::size_t v=0U;v<unit.exported.size();++v) {
        if (unit.exported[v]!=0U) inputs.push_back(stx_priroda::Value{static_cast<Index>(v)});
    }
    if (!inputs.empty()) static_cast<void>(result.append(stx_priroda::Kind::marker,Bank::none,0U,inputs));
    return result;
}

stx_priroda::Tape reordered(const stx_priroda::Tape& source,const std::span<const Index> order) {
    stx_priroda::Tape result{};
    result.parameters=source.parameters;
    const Index inputs=static_cast<Index>(source.parameters.size());
    std::vector<Index> moved(source.code.size(),none);
    std::vector<Index> all(order.begin(),order.end());
    for (std::size_t k=order.size();k<source.code.size();++k) all.push_back(static_cast<Index>(k));
    std::vector<stx_priroda::Value> operands{};
    for (const Index id : all) {
        const stx_priroda::Operation& op=source.code.at(id);
        operands.clear();
        for (Index k=id==0U ? 0U : source.code[id-1U].inputs_end;k<op.inputs_end;++k) {
            const Index value=source.operands[k].id;
            operands.push_back(stx_priroda::Value{value<inputs ? value : moved[value-inputs]});
        }
        moved[id]=result.append(op.kind,op.bank,op.charge,operands).id;
    }
    return result;
}
} // namespace stx_fences
