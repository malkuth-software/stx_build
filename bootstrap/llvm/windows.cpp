#include "windows.hpp"
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/ErrorHandling.h>
#include <algorithm>
#include <limits>

namespace stx_boot {
namespace {
using namespace stx_priroda::dispatch;
using llvm::Instruction;
using stx_priroda::Budget;
using stx_priroda::Tick;

void weigh(Dates& total,const Dates& cost,const Visits visits) {
    constexpr Cost unit=256U;
    Index ignored=0U;
    add(total.minimum,scale(cost.minimum*unit,visits),ignored);
    add(total.padded,scale(cost.padded*unit,visits),ignored);
}

// Values that a call standing at this position evicts.
[[nodiscard]] Cost across(const Instruction& op,const Index position,const Lives& lives) {
    if (!llvm::isa<llvm::CallBase>(op) || !emits(op) || !lives.known()) return 0U;
    if (llvm::isa<llvm::IntrinsicInst>(op) && !op.mayReadOrWriteMemory()) return 0U;
    stx_priroda::Pressure live=lives.before(position+1U);
    if (!(*op.getType()).isVoidTy() && lives.wanted(op,position+1U)) {
        live.integer-=static_cast<Index>(bank(op)==Bank::integer && live.integer);
        live.vector-=static_cast<Index>(bank(op)==Bank::vector && live.vector);
    }
    return stx_gate::evicted_by_call(target(),live);
}

[[nodiscard]] bool chain(const Op& first,const Op& next) {
    if (first.kind!=Kind::arithmetic || next.kind!=Kind::arithmetic) return false;
    const Instruction& op=*first.instruction;
    const bool private_value=op.hasOneUse() && *op.user_begin()==next.instruction;
    return private_value;
}
} // namespace

void Windows::partition(const std::span<Op> block,const Index operands,const Phase phase) {
    jobs_.clear();
    owner_.resize(block.size());
    Index calls=0U;
    for (Index k=0U;k<block.size();++k) {
        // On the line a run of work takes as many places as it has
        // operations, so it is never one site there.
        if (k && phase==Phase::anchors && stx_gate::study().two_starts && chain(block[k-1U],block[k])) {
            jobs_.back().last=k+1U;
        } else {
            jobs_.push_back(Group{k,k+1U,calls});
        }
        owner_[k]=static_cast<Index>(jobs_.size()-1U);
        calls+=static_cast<Index>(block[k].kind==Kind::call);
    }
    planner_.begin(target(),static_cast<Index>(jobs_.size()),operands+static_cast<Index>(block.size()));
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
        if (!head.bounded) planner_.unbounded(Site{j});
    }
}

// What the block costs in its present order. Fixed operations and calls
// keep their time, so only the windows between them are priced. Every
// instruction is counted as work.
stx_gate::Price Windows::measure(llvm::BasicBlock& block,const llvm::DataLayout& layout,
                                 llvm::AAResults& aliases,Lives& lives) {
    lives.scan(block);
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
        total.evictions+=across(*items[i].instruction,i,lives);
        left=i+1U;
        operands=0U;
        if (!length || !admissible(length,names)) continue;
        const std::span<Op> window=items.subspan(first,length);
        partition(window,static_cast<Index>(names),Phase::stalls);
        binder_.bind(window,owner_,Setting{lives,first,i,false},aliases,unused,planner_);
        stx_gate::append(total,planner_.present());
    }
    total.work=0U;
    for (const Op& item : items) total.work+=static_cast<Cost>(emits(*item.instruction));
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
                      Lives& lives,const Visits visits,Metrics& totals) {
    Exposure result{};
    // The outer phase may have moved work across a call, so each phase
    // takes its positions again.
    lives.scan(*(*block.front().instruction).getParent());
    Index left=0U;
    for (Index i=0;i<block.size();++i) {
        const Kind kind=block[i].kind;
        if (kind!=Kind::fixed && !(phase==Phase::stalls && kind==Kind::call)) continue;
        classify(*block[i].instruction,totals.memory);
        const Index first=left;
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
            result.capped=true;
            continue;
        }
        partition(window,static_cast<Index>(operands),phase);
        binder_.bind(window,owner_,Setting{lives,first,i,false},aliases,totals.memory,planner_);
        stx_gate::Decision decision{};
        if (held_) {
            decision.before=planner_.present();
            decision.proposed=decision.before;
        } else decision=planner_.settle();
        const bool won=decision.verdict==stx_gate::Verdict::improved;
        const stx_gate::Price& kept=won?decision.proposed:decision.before;
        const Budget limits=stx_priroda::budget(target());
        const bool pressure=kept.peak.integer>limits.integer_values ||
                            kept.peak.vector>limits.vector_values;
        totals.gate.note(decision);
        weigh(totals.weighted.before,decision.before.finish,visits);
        weigh(totals.weighted.proposed,decision.proposed.finish,visits);
        weigh(totals.weighted.committed,kept.finish,visits);
        Index unused=0U;
        add(totals.evictions_before,scale(decision.before.evictions*256U,visits),unused);
        add(totals.evictions_after,scale(kept.evictions*256U,visits),unused);
        totals.sites+=length;
        totals.groups+=jobs_.size();
        totals.choices+=decision.choices;
        totals.constrained+=static_cast<Cost>(pressure);
        result.fast+=kept.finish.minimum;
        result.padded+=kept.finish.padded+kept.evictions*stx_gate::eviction.padded;
        if (won) commit(window,*block[i].instruction,totals);
    }
    return result;
}
} // namespace stx_boot
