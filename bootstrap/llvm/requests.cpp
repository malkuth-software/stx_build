#include "requests.hpp"
#include "binder.hpp"
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/MemoryLocation.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/raw_ostream.h>
#include <algorithm>
#include <bit>

namespace stx_boot {
namespace {
using llvm::BasicBlock;
using llvm::Instruction;
using stx_priroda::Bank;
using stx_priroda::Pressure;

constexpr std::array<const char*,static_cast<std::size_t>(Origin::count)> origin_names{"computed","carried","enclosed"};
constexpr std::array<const char*,static_cast<std::size_t>(Stop::count)> stop_names{
    "birth","entry","loop","length","unequal","repeats","handler","store","call","unsafe","ordered","wide","cache","registers"};

[[nodiscard]] std::size_t octave(const Cost lead) noexcept {
    if (!lead) return 0U;
    return std::min<std::size_t>(static_cast<std::size_t>(std::bit_width(lead)),Requests::octaves-1U);
}

[[nodiscard]] std::size_t at(const Origin origin) noexcept { return static_cast<std::size_t>(origin); }
[[nodiscard]] std::size_t at(const Stop stop) noexcept { return static_cast<std::size_t>(stop); }

// An intrinsic that touches no memory is arithmetic.
[[nodiscard]] bool pure_builtin(const Instruction& op) {
    const llvm::IntrinsicInst* builtin=llvm::dyn_cast<llvm::IntrinsicInst>(&op);
    return builtin && !op.mayReadOrWriteMemory() && !op.mayHaveSideEffects();
}

[[nodiscard]] bool is_call(const Instruction& op) {
    return llvm::isa<llvm::CallBase>(op) && !llvm::isa<llvm::IntrinsicInst>(op);
}

// The platform's register budget under the pricing in force (rule 9): 28
// integer and 32 vector on Arm64 by line. Inside it a held value is free;
// beyond it every value that does not fit is an eviction (rules 2 and 12),
// which is added work, so the hold is refused.
[[nodiscard]] Cost room(const Bank bank) {
    const stx_priroda::Budget limits=stx_priroda::budget(target());
    return bank==Bank::vector?limits.vector_values:limits.integer_values;
}

[[nodiscard]] Index live_in(const Pressure& live,const Bank bank) noexcept {
    return bank==Bank::vector?live.vector:live.integer;
}

// What reads the load, one letter each, for the table: a call argument (a),
// a return (r), a PHI (p), a stored value (s), an address (m), a comparison
// (c), anything else (o); upper case when the reader is in another block.
void readers(const llvm::LoadInst& load,std::array<char,9>& out) {
    out.fill('\0');
    std::size_t k=0U;
    for (const llvm::User* user : load.users()) {
        if (k+1U>=out.size()) break;
        const Instruction* reader=llvm::dyn_cast<Instruction>(user);
        if (!reader) continue;
        char c='o';
        if (llvm::isa<llvm::CallBase>(*reader)) c='a';
        else if (llvm::isa<llvm::ReturnInst>(*reader)) c='r';
        else if (llvm::isa<llvm::PHINode>(*reader)) c='p';
        else if (const llvm::StoreInst* store=llvm::dyn_cast<llvm::StoreInst>(reader)) c=(*store).getValueOperand()==&load?'s':'m';
        else if (const llvm::LoadInst* next=llvm::dyn_cast<llvm::LoadInst>(reader)) c=(*next).getPointerOperand()==&load?'m':'o';
        else if (llvm::isa<llvm::GetElementPtrInst>(*reader)) c='m';
        else if (llvm::isa<llvm::CmpInst>(*reader)) c='c';
        if ((*reader).getParent()!=load.getParent()) c=static_cast<char>(c-'a'+'A');
        out[k++]=c;
    }
    if (!k) out[0]='-';
}

// Whether a reader needs the loaded value in a register fixed by others: a
// call's operand (an argument register), a return (the result register) or
// a PHI (the register the join holds the value in). Loaded just before such
// a reader, the load writes that register itself. Held over a lead, the
// register is wanted by other values in between and the value lands in
// another one, so the reader needs a copy (docs/requests.md).
[[nodiscard]] bool fixed_reader(const llvm::LoadInst& load) {
    for (const llvm::User* user : load.users()) {
        if (llvm::isa<llvm::CallBase,llvm::ReturnInst,llvm::PHINode>(user)) return true;
    }
    return false;
}

void raise(Pressure& live,const Bank bank) noexcept {
    live.integer+=static_cast<Index>(bank==Bank::integer);
    live.vector+=static_cast<Index>(bank==Bank::vector);
}
} // namespace

void Requester::prepare(llvm::Function& function,Lives& lives) {
    pressure_.clear();
    across_.clear();
    staged_.clear();
    most_across_=Pressure{};
    if (!lives.known()) return;
    for (const BasicBlock& block : function) {
        lives.scan(block);
        Index position=0U;
        for (const Instruction& op : block) {
            pressure_.try_emplace(&op,lives.before(position));
            if (is_call(op) || (llvm::isa<llvm::IntrinsicInst>(op) && op.mayReadOrWriteMemory())) {
                Pressure live=lives.before(position+1U);
                if (!(*op.getType()).isVoidTy() && lives.wanted(op,position+1U)) {
                    live.integer-=static_cast<Index>(bank(op)==Bank::integer && live.integer);
                    live.vector-=static_cast<Index>(bank(op)==Bank::vector && live.vector);
                }
                across_.try_emplace(&op,live);
                if (is_call(op)) {
                    most_across_.integer=std::max(most_across_.integer,live.integer);
                    most_across_.vector=std::max(most_across_.vector,live.vector);
                }
            }
            ++position;
        }
    }
}

// Whether the address reads anything from memory or a call on its way.
bool Requester::from_content(const llvm::Value& address) {
    constexpr std::size_t visit_limit=4096U;
    stack_.assign(1U,&address);
    visited_.clear();
    while (!stack_.empty()) {
        const llvm::Value* value=stack_.back();
        stack_.pop_back();
        if (!visited_.insert(value).second) continue;
        if (visited_.size()>visit_limit) return true;
        const Instruction* op=llvm::dyn_cast<Instruction>(value);
        if (!op) continue;
        if (llvm::isa<llvm::AllocaInst>(*op)) continue;
        if (llvm::isa<llvm::CallBase>(*op) && !pure_builtin(*op)) return true;
        if ((*op).mayReadOrWriteMemory()) return true;
        for (const llvm::Use& use : (*op).operands()) stack_.push_back(use.get());
    }
    return false;
}

void Requester::need(const Instruction& op) {
    for (const llvm::Use& use : op.operands()) {
        if (llvm::isa<Instruction>(use.get())) needs_.insert(use.get());
    }
}

Cost Requester::lines_of(const Instruction& op) const {
    const llvm::DataLayout& layout=op.getDataLayout();
    const auto span=[](const Cost bytes) { return bytes/line_bytes+2U; };
    if (const llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(&op))
        return span(layout.getTypeStoreSize((*load).getType()).getKnownMinValue());
    if (const llvm::StoreInst* store=llvm::dyn_cast<llvm::StoreInst>(&op))
        return span(layout.getTypeStoreSize((*(*store).getValueOperand()).getType()).getKnownMinValue());
    if (const llvm::MemIntrinsic* block=llvm::dyn_cast<llvm::MemIntrinsic>(&op)) {
        const llvm::ConstantInt* length=llvm::dyn_cast<llvm::ConstantInt>((*block).getLength());
        if (!length || (*length).getValue().getActiveBits()>32U) return line_budget+1U;
        const Cost bytes=(*length).getZExtValue();
        return llvm::isa<llvm::MemTransferInst>(*block)?2U*span(bytes):span(bytes);
    }
    if (const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(&op)) {
        if (pure_builtin(op)) return 0U;
        if (llvm::isa<llvm::IntrinsicInst>(op)) {
            const llvm::IntrinsicInst& builtin=llvm::cast<llvm::IntrinsicInst>(op);
            if (builtin.isAssumeLikeIntrinsic() || builtin.isLifetimeStartOrEnd()) return 0U;
            return line_budget+1U;
        }
        // Each tick of the callee's longest path issues at most two
        // instructions, and each touches at most two lines.
        const std::optional<Cost> upper=(*bound_)(*call);
        if (!upper || *upper>line_budget) return line_budget+1U;
        return 4U*(*upper);
    }
    return 0U;
}

// The value would be live just before op. A call it crosses must keep it in
// a register the call preserves, and the function may not need more of
// those than it already does, so that no save is added to its entry.
std::optional<Stop> Requester::hold_over(const llvm::LoadInst& load,const Instruction& op,Walk& state) {
    const Bank kind=bank(load);
    if (pressure_.empty() || (kind!=Bank::integer && kind!=Bank::vector)) return Stop::registers;
    const llvm::DenseMap<const Instruction*,Pressure>::const_iterator live=pressure_.find(&op);
    if (live==pressure_.end()) return Stop::registers;
    state.peak=std::max<Cost>(state.peak,live_in((*live).second,kind));
    if (live_in((*live).second,kind)+1U>room(kind)) return Stop::registers;
    // One announcement in flight at a place: holds do not stack.
    if (staged_.contains(&op)) return Stop::registers;
    const llvm::DenseMap<const Instruction*,Pressure>::const_iterator through=across_.find(&op);
    if (through!=across_.end()) {
        const llvm::DataLayout& layout=load.getDataLayout();
        const bool wide=kind==Bank::vector && layout.getTypeSizeInBits(load.getType()).getKnownMinValue()>64U;
        const Index kept=kind==Bank::vector?(wide?0U:vector_preserved):integer_preserved;
        const Index most=std::min<Index>(live_in(most_across_,kind),kept);
        if (live_in((*through).second,kind)+1U>most) return Stop::registers;
        crossed_.push_back(&op);
    }
    held_.push_back(&op);
    return std::nullopt;
}

std::optional<Stop> Requester::passes(const llvm::LoadInst& load,const llvm::MemoryLocation& where,
                                      const Instruction& op,Walk& state,const bool legal) {
    if (llvm::isa<llvm::FenceInst>(op) || op.isAtomic() || op.isVolatile()) {
        if (legal) return Stop::ordered;
    }
    if (llvm::isa<llvm::StoreInst>(op)) {
        const bool writes=llvm::isModSet((*aliases_).getModRefInfo(&op,where));
        ++state.stores_passed;
        state.stores_cleared+=static_cast<Cost>(!writes);
        if (writes && legal) return Stop::store;
    } else if (op.mayWriteToMemory()) {
        const bool writes=llvm::isModSet((*aliases_).getModRefInfo(&op,where));
        if (is_call(op)) {
            ++state.calls_passed;
            state.calls_cleared+=static_cast<Cost>(!writes);
        }
        if (writes && legal) return Stop::call;
    } else if (is_call(op)) {
        ++state.calls_passed;
        ++state.calls_cleared;
    }
    if (!legal) return std::nullopt;
    const bool returns=llvm::isGuaranteedToTransferExecutionToSuccessor(&op);
    if (!returns && !(*proofs_).speculates(load,op)) return Stop::unsafe;
    state.lines+=lines_of(op);
    if (state.lines>line_budget) return Stop::cache;
    if (std::optional<Stop> stop=hold_over(load,op,state)) return stop;
    state.speculative=state.speculative || !returns;
    state.through_call=state.through_call || is_call(op);
    return std::nullopt;
}

// Whether control can come back to the block above without passing the
// load's block: around a loop, or a cycle LoopInfo does not name. Then the
// block above runs more often than the load's, and the load would run more
// often too (rule 11), although the load's block post-dominates it.
bool Requester::repeats(const BasicBlock& home,const BasicBlock& to) {
    constexpr std::size_t limit=256U;
    between_.clear();
    seen_.clear();
    seen_.insert(&home);
    for (const BasicBlock* next : llvm::successors(&to)) {
        if (next==&to) return true;
        if (seen_.insert(next).second) between_.push_back(next);
    }
    for (std::size_t k=0U;k<between_.size();++k) {
        if (between_.size()>limit) return true;
        for (const BasicBlock* next : llvm::successors(between_[k])) {
            if (next==&to) return true;
            if (seen_.insert(next).second) between_.push_back(next);
        }
    }
    return false;
}

// From the start of block to the end of the block above, which is its
// immediate dominator. Every block that control can pass through in between
// is checked as if the load passed all of it.
std::optional<Stop> Requester::step(const llvm::LoadInst& load,const llvm::MemoryLocation& where,
                                    const BasicBlock& from,const BasicBlock& to,Walk& state) {
    const BasicBlock& home=*load.getParent();
    if (!(*followers_).dominates(&home,&to)) return Stop::unequal;
    if (repeats(home,to)) return Stop::repeats;
    if (from.isEHPad() || to.isEHPad()) return Stop::handler;
    const Instruction& end=*to.getTerminator();
    if (!branches(end) && !llvm::isa<llvm::InvokeInst>(end)) return Stop::handler;
    between_.clear();
    seen_.clear();
    seen_.insert(&to);
    seen_.insert(&from);
    for (const BasicBlock* before : llvm::predecessors(&from)) {
        if (seen_.insert(before).second) between_.push_back(before);
    }
    for (std::size_t k=0U;k<between_.size();++k) {
        if (between_.size()>between_limit) return Stop::wide;
        const BasicBlock& block=*between_[k];
        if (block.isEHPad() || !enterable(block)) return Stop::handler;
        if ((*loops_).getLoopFor(&block)!=(*loops_).getLoopFor(&home)) return Stop::loop;
        for (const BasicBlock* before : llvm::predecessors(&block)) {
            if (seen_.insert(before).second) between_.push_back(before);
        }
    }
    // Ordered by the function's own block order, so that the checks and
    // what they find do not depend on the order of predecessor lists.
    for (const BasicBlock& block : *home.getParent()) {
        if (&block==&to || &block==&from || !seen_.contains(&block)) continue;
        for (const Instruction& op : block) {
            if (std::optional<Stop> stop=passes(load,where,op,state,true)) return stop;
            state.side_calls+=static_cast<Cost>(is_call(op));
        }
        ++state.between;
    }
    return std::nullopt;
}

Requester::Walk Requester::walk(llvm::LoadInst& load,const bool legal) {
    Walk state{};
    needs_.clear();
    carried_.clear();
    held_.clear();
    crossed_.clear();
    need(load);
    const llvm::MemoryLocation where=llvm::MemoryLocation::get(&load);
    const BasicBlock* home=load.getParent();
    const llvm::Loop* loop=(*loops_).getLoopFor(home);
    BasicBlock* block=load.getParent();
    Instruction* op=load.getPrevNode();
    state.place=&load;
    if (legal) {
        if (std::optional<Stop> stop=hold_over(load,load,state)) {
            state.stop=*stop;
            return state;
        }
    }
    for (;;) {
        if (!op || llvm::isa<llvm::PHINode>(*op) || (*op).isEHPad()) {
            // The top of the block. A PHI or handler entry the address
            // needs is its birth.
            for (const Instruction& head : *block) {
                if (!llvm::isa<llvm::PHINode>(head) && !head.isEHPad()) break;
                if (needs_.contains(&head)) {
                    state.stop=Stop::birth;
                    return state;
                }
            }
            if (block==&(*block).getParent()->getEntryBlock()) {
                state.stop=Stop::entry;
                return state;
            }
            if ((*loops_).isLoopHeader(block)) {
                state.stop=Stop::loop;
                return state;
            }
            const llvm::DomTreeNode* node=(*dominators_).getNode(block);
            if (!node || !(*node).getIDom()) {
                state.stop=Stop::entry;
                return state;
            }
            BasicBlock* above=(*(*node).getIDom()).getBlock();
            if ((*loops_).getLoopFor(above)!=loop) {
                state.stop=Stop::loop;
                return state;
            }
            if (state.blocks>=block_limit) {
                state.stop=Stop::length;
                return state;
            }
            ++state.blocks;
            const bool equal=(*followers_).dominates(home,above);
            state.unequal+=static_cast<Cost>(!equal);
            if (legal) {
                const Walk before=state;
                const std::size_t held=held_.size();
                const std::size_t crossed=crossed_.size();
                if (std::optional<Stop> stop=step(load,where,*block,*above,state)) {
                    state=before;
                    held_.resize(held);
                    crossed_.resize(crossed);
                    state.stop=*stop;
                    return state;
                }
            } else if (above->isEHPad() || block->isEHPad()) {
                state.stop=Stop::handler;
                return state;
            }
            block=above;
            op=(*block).getTerminator();
            continue;
        }
        if (needs_.contains(op)) {
            if (!movable(*op)) {
                state.stop=Stop::birth;
                return state;
            }
            // It goes up with the load and is no place of its own.
            carried_.push_back(op);
            need(*op);
            op=(*op).getPrevNode();
            continue;
        }
        if (!(*op).isTerminator() || !branches(*op)) {
            if (std::optional<Stop> stop=passes(load,where,*op,state,legal)) {
                state.stop=*stop;
                return state;
            }
        } else if (legal) {
            if (std::optional<Stop> stop=hold_over(load,*op,state)) {
                state.stop=*stop;
                return state;
            }
        }
        state.lead+=static_cast<Cost>(emits(*op,*folds_));
        if (state.lead>=step_limit) {
            state.stop=Stop::length;
            return state;
        }
        if (legal) {
            state.place=op;
            state.placed=state.blocks;
        }
        op=(*op).getPrevNode();
    }
}

void Requester::commit(llvm::LoadInst& load,const Walk& state) {
    // Topmost first, each directly before the place, so that they keep
    // their order and come before the load.
    Instruction& place=*state.place;
    for (std::size_t k=carried_.size();k!=0U;--k) {
        Instruction& op=*carried_[k-1U];
        if ((*dominators_).dominates(&op,&place)) continue;
        op.moveBefore(place.getIterator());
        if (state.speculative) op.dropUBImplyingAttrsAndMetadata();
    }
    load.moveBefore(place.getIterator());
    if (state.speculative) load.dropUBImplyingAttrsAndMetadata();
    if (state.placed) load.updateLocationAfterHoist();
    // What the next walks see: the value is held over every place passed.
    const Bank kind=bank(load);
    for (const Instruction* op : held_) {
        const llvm::DenseMap<const Instruction*,Pressure>::iterator live=pressure_.find(op);
        if (live!=pressure_.end()) raise((*live).second,kind);
        staged_.insert(op);
    }
    for (const Instruction* op : crossed_) {
        const llvm::DenseMap<const Instruction*,Pressure>::iterator live=across_.find(op);
        if (live!=across_.end()) raise((*live).second,kind);
    }
}

void Requester::run(llvm::Function& function,Proofs& proofs,Lives& lives,const Folds& folds,const CallBound bound,
                    const bool moving,llvm::raw_ostream* const table,Requests& totals) {
    proofs_=&proofs;
    lives_=&lives;
    folds_=&folds;
    bound_.emplace(bound);
    aliases_=&proofs.aliases(function);
    dominators_=&proofs.dominators(function);
    followers_=&proofs.followers(function);
    loops_=&proofs.loops(function);
    const llvm::BlockFrequencyInfo& frequencies=proofs.frequencies(function);
    prepare(function,lives);
    totals.unknown_lives+=static_cast<Cost>(!lives.known());
    loads_.clear();
    for (BasicBlock& block : function) {
        for (Instruction& op : block) {
            llvm::LoadInst* load=llvm::dyn_cast<llvm::LoadInst>(&op);
            if (!load || !(*load).isSimple() || (*(*load).getPointerOperand()).isSwiftError()) continue;
            loads_.push_back(load);
        }
    }
    for (llvm::LoadInst* load : loads_) {
        const Cost weight=visits_of(*(*load).getParent(),frequencies).parts/256U;
        const bool content=from_content(*(*load).getPointerOperand());
        const Walk whole=walk(*load,false);
        const Origin origin=!content?Origin::computed:
            (whole.stop==Stop::birth && whole.lead<few)?Origin::enclosed:Origin::carried;
        Walk legal=walk(*load,true);
        // A load that may now run where it would have faulted needs the
        // proof at the place it finally goes, not only at what it passed.
        if (legal.place!=load && legal.speculative && !proofs.speculates(*load,*legal.place)) {
            legal=Walk{};
            legal.stop=Stop::unsafe;
            legal.place=load;
        }
        const bool moves=legal.place!=load;
        // Within one stretch between calls the later schedulers order the
        // block again, so only a move across a block or a call lasts.
        const bool lasting=moves && (legal.placed || legal.through_call);
        const bool fixed=lasting && fixed_reader(*load);
        totals.fixed+=static_cast<Cost>(fixed);
        const bool committed=moving && lasting && !fixed;
        ++totals.loads;
        totals.weight+=weight;
        ++totals.by_origin[at(origin)];
        totals.by_origin_weight[at(origin)]+=weight;
        ++totals.lead[at(origin)][octave(whole.lead)];
        totals.lead_weight[at(origin)][octave(whole.lead)]+=weight;
        ++totals.legal[at(origin)][octave(legal.lead)];
        totals.legal_weight[at(origin)][octave(legal.lead)]+=weight;
        ++totals.stops[at(legal.stop)];
        totals.stops_weight[at(legal.stop)]+=weight;
        if (origin!=Origin::enclosed && whole.lead>legal.lead)
            totals.blocked_weight[at(legal.stop)]+=weight*(whole.lead-legal.lead);
        totals.calls+=whole.calls_passed;
        totals.calls_cleared+=whole.calls_cleared;
        totals.stores+=whole.stores_passed;
        totals.stores_cleared+=whole.stores_cleared;
        totals.branches+=whole.blocks;
        totals.branches_unequal+=whole.unequal;
        if (lasting) {
            ++totals.lasting;
            totals.lasting_weight+=weight;
        } else if (moves) {
            ++totals.local;
        }
        if (table) {
            std::array<char,9> read{};
            readers(*load,read);
            (*table)<<function.getName()<<'\t'<<origin_names[at(origin)]<<'\t'<<weight<<'\t'<<whole.lead<<'\t'
                    <<stop_names[at(whole.stop)]<<'\t'<<legal.lead<<'\t'<<stop_names[at(legal.stop)]<<'\t'
                    <<legal.placed<<'\t'<<static_cast<unsigned>(legal.through_call)<<'\t'<<whole.calls_passed<<'\t'
                    <<whole.calls_cleared<<'\t'<<whole.stores_passed<<'\t'<<whole.stores_cleared<<'\t'
                    <<whole.blocks<<'\t'<<whole.unequal<<'\t'<<static_cast<unsigned>(committed)<<'\t'<<legal.peak<<'\t'<<read.data()<<'\t'
                    <<legal.between<<'\t'<<legal.side_calls<<'\n';
        }
        if (!committed) continue;
        ++totals.moved;
        totals.moved_weight+=weight;
        totals.moved_blocks+=static_cast<Cost>(legal.placed!=0U);
        totals.moved_calls+=static_cast<Cost>(legal.through_call);
        totals.moved_carried+=carried_.size();
        totals.moved_lead+=legal.lead;
        totals.speculated+=static_cast<Cost>(legal.speculative);
        commit(*load,legal);
    }
    loads_.clear();
    bound_.reset();
    proofs_=nullptr;
    lives_=nullptr;
    folds_=nullptr;
}

void print(llvm::raw_ostream& out,const Requests& data) {
    const auto list=[&out](const auto& values) {
        out<<'[';
        for (std::size_t k=0U;k<values.size();++k) out<<(k?",":"")<<values[k];
        out<<']';
    };
    out<<"{\"loads\":"<<data.loads<<",\"weight_x256\":"<<data.weight<<",\"origins\":{";
    for (std::size_t k=0U;k<origin_names.size();++k) {
        out<<(k?",":"")<<'"'<<origin_names[k]<<"\":{\"loads\":"<<data.by_origin[k]<<",\"weight_x256\":"
           <<data.by_origin_weight[k]<<",\"lead\":";
        list(data.lead[k]);
        out<<",\"lead_weight\":";
        list(data.lead_weight[k]);
        out<<",\"legal\":";
        list(data.legal[k]);
        out<<",\"legal_weight\":";
        list(data.legal_weight[k]);
        out<<'}';
    }
    out<<"},\"stops\":{";
    for (std::size_t k=0U;k<stop_names.size();++k) {
        out<<(k?",":"")<<'"'<<stop_names[k]<<"\":{\"loads\":"<<data.stops[k]<<",\"weight_x256\":"
           <<data.stops_weight[k]<<",\"blocked_lead_x256\":"<<data.blocked_weight[k]<<'}';
    }
    out<<"},\"calls\":"<<data.calls<<",\"calls_cleared\":"<<data.calls_cleared<<",\"stores\":"<<data.stores
       <<",\"stores_cleared\":"<<data.stores_cleared<<",\"branches\":"<<data.branches
       <<",\"branches_unequal\":"<<data.branches_unequal<<",\"lasting\":"<<data.lasting
       <<",\"lasting_weight_x256\":"<<data.lasting_weight<<",\"local\":"<<data.local
       <<",\"moved\":"<<data.moved<<",\"moved_weight_x256\":"<<data.moved_weight
       <<",\"moved_blocks\":"<<data.moved_blocks<<",\"moved_calls\":"<<data.moved_calls
       <<",\"moved_carried\":"<<data.moved_carried<<",\"moved_lead\":"<<data.moved_lead
       <<",\"speculated\":"<<data.speculated<<",\"fixed\":"<<data.fixed<<",\"unknown_lives\":"<<data.unknown_lives<<'}';
}
} // namespace stx_boot
