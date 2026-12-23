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

// Operations that take a place on the line.
[[nodiscard]] Index priced(const std::span<const Op> window) {
    Index count=0U;
    for (const Op& op : window) count+=static_cast<Index>(op.kind!=Kind::folded);
    return count;
}

[[nodiscard]] bool chain(const Op& first,const Op& next) {
    if (first.kind!=Kind::arithmetic || next.kind!=Kind::arithmetic) return false;
    const Instruction& op=*first.instruction;
    const bool private_value=op.hasOneUse() && *op.user_begin()==next.instruction;
    return private_value;
}
} // namespace

Cost across(const Instruction& op,const Index position,const Lives& lives,const Folds& folds) {
    if (!llvm::isa<llvm::CallBase>(op) || !emits(op,folds) || !lives.known()) return 0U;
    if (llvm::isa<llvm::IntrinsicInst>(op) && !op.mayReadOrWriteMemory()) return 0U;
    stx_priroda::Pressure live=lives.before(position+1U);
    if (!(*op.getType()).isVoidTy() && lives.wanted(op,position+1U)) {
        live.integer-=static_cast<Index>(bank(op)==Bank::integer && live.integer);
        live.vector-=static_cast<Index>(bank(op)==Bank::vector && live.vector);
    }
    return stx_gate::evicted_by_call(target(),live);
}

void Windows::partition(const std::span<Op> block,const Index operands,const Phase phase) {
    jobs_.clear();
    owner_.resize(block.size());
    Index calls=0U;
    weaver_.clear();
    for (Index k=0U;k<block.size();++k) {
        if (block[k].kind==Kind::folded) {
            owner_[k]=absent;
            weaver_.add(*block[k].instruction,0U,false);
            continue;
        }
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
                                 llvm::AAResults& aliases,Lives& lives,
                                 const Folds& folds) {
    lives.scan(block);
    scratch_.clear();
    for (Instruction& op : block) scratch_.push_back(describe(op,layout,folds));
    stx_gate::Price total{};
    const std::span<Op> items=scratch_;
    Index left=0U;
    Memory unused{};
    for (Index i=0U;i<items.size();++i) {
        const Kind kind=items[i].kind;
        if (kind!=Kind::fixed && kind!=Kind::call) continue;
        const Index first=left;
        const Index length=i-left;
        if (stx_gate::study().evictions) total.evictions+=across(*items[i].instruction,i,lives,folds);
        left=i+1U;
        const std::span<Op> window=items.subspan(first,length);
        const Cost names=binder_.reads(window,folds);
        if (!priced(window) || !admissible(length,names)) continue;
        partition(window,static_cast<Index>(names),Phase::stalls);
        binder_.bind(window,owner_,Setting{lives,folds,first,i,false},aliases,unused,planner_);
        stx_gate::append(total,planner_.present());
    }
    total.work=0U;
    for (const Op& item : items) total.work+=static_cast<Cost>(emits(*item.instruction,folds));
    return total;
}

// Folded operations go directly before the first that reads them.
void Windows::weave(const Instruction& reader) {
    woven_.clear();
    weaver_.before(reader,woven_);
    for (const Weaver::Item& item : woven_) sorted_.push_back(Op{item.instruction,Kind::folded});
}

void Windows::commit(const std::span<Op> block,Instruction& end,Metrics& totals) {
    sorted_.clear();
    Index calls=0U;
    Index moved=0U;
    Index place=0U;
    for (const Index index : planner_.route()) {
        const Group& group=jobs_[index];
        for (Index p=group.first;p<group.last;++p) {
            const Op& op=block[p];
            if (index!=place) {
                ++moved;
                totals.moved_calls+=static_cast<Cost>(op.kind==Kind::call);
            }
            totals.across_calls+=static_cast<Cost>(calls!=group.calls);
            calls+=static_cast<Index>(op.kind==Kind::call);
            weave(*op.instruction);
            sorted_.push_back(op);
        }
        ++place;
    }
    // Read only after the window.
    woven_.clear();
    weaver_.rest(woven_);
    for (const Weaver::Item& item : woven_) sorted_.push_back(Op{item.instruction,Kind::folded});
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
                      Lives& lives,const Folds& folds,const Visits visits,Metrics& totals) {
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
        const Index work=priced(window);
        if (!work) continue;
        bool call=false;
        Index last=0U;
        for (Index k=0U;k<window.size();++k) {
            call|=window[k].kind==Kind::call;
            if (window[k].kind!=Kind::folded) last=k;
        }
        if (phase==Phase::anchors && !call) continue;
        const Cost operands=binder_.reads(window,folds);
        if (work==1U) {
            const Service& only=window[last].service;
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
        binder_.bind(window,owner_,Setting{lives,folds,first,i,false},aliases,totals.memory,planner_);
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
        totals.sites+=work;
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
