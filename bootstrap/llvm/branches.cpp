#include "branches.hpp"
#include <ready_bridge.hpp>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/ErrorHandling.h>
#include <algorithm>
#include <iterator>

namespace stx_boot {
namespace {
using llvm::BasicBlock;
using llvm::Instruction;
using stx_gate::Dates;
using stx_gate::Exit;

void count_end(const Instruction& end,Ends& totals) {
    const llvm::IntrinsicInst* builtin=llvm::dyn_cast<llvm::IntrinsicInst>(&end);
    if (builtin && ((*builtin).isAssumeLikeIntrinsic() || (*builtin).isLifetimeStartOrEnd())) ++totals.marker;
    else if (llvm::isa<llvm::CallBase>(end) && !builtin) ++totals.call;
    else if (end.isVolatile() || end.isAtomic()) ++totals.ordered;
    else if (builtin && end.mayReadOrWriteMemory()) ++totals.effect;
    else ++totals.opaque;
}

// The path stopped at this block's terminator.
void count_stop(const BasicBlock& block,const bool full,Ends& totals) {
    const Instruction& end=*block.getTerminator();
    if (end.getNumSuccessors()==0U) ++totals.leaves;
    else if (!branches(end)) ++totals.jump;
    else if (full) ++totals.limit;
    else {
        bool joins=false;
        for (const BasicBlock* to : llvm::successors(&block)) joins=joins || enterable(*to);
        totals.join+=static_cast<Cost>(joins);
        totals.handler+=static_cast<Cost>(!joins);
    }
}
} // namespace

void Branches::link(llvm::Function& function,const llvm::BlockFrequencyInfo& frequencies,Paths& totals) {
    next_.clear();
    for (BasicBlock& block : function) {
        Instruction& end=*block.getTerminator();
        if (block.isEHPad() || !branches(end)) continue;
        BasicBlock* chosen=nullptr;
        Cost most=0U;
        Cost open=0U;
        for (BasicBlock* to : llvm::successors(&block)) {
            if (!enterable(*to) || (*to).getSinglePredecessor()!=&block) continue;
            ++open;
            const Cost visited=visits_of(*to,frequencies).parts;
            // An equal estimate keeps the earlier successor.
            if (chosen && visited<=most) continue;
            chosen=to;
            most=visited;
        }
        if (!chosen) continue;
        next_.try_emplace(&block,chosen);
        totals.passed_over+=open-1U;
    }
}

void Branches::run(llvm::Function& function,const llvm::DataLayout& layout,Proofs& proofs,
                   const Tails& tails,Lives& lives,Paths& totals) {
    tails_=&tails;
    lives_=&lives;
    link(function,proofs.frequencies(function),totals);
    for (BasicBlock& head : function) {
        if (head.isEHPad()) continue;
        // A block that continues another path is not a head. A ring of such
        // blocks has no way in and is left alone.
        const BasicBlock* before=head.getSinglePredecessor();
        if (before && next_.lookup(before)==&head) continue;
        path_.assign(1U,&head);
        while (BasicBlock* to=next_.lookup(path_.back())) {
            if (path_.size()==block_limit) {
                // The rest of a very long path starts again as its own.
                ++totals.paths;
                totals.blocks+=path_.size();
                walk(layout,proofs,totals);
                path_.clear();
            }
            path_.push_back(to);
        }
        ++totals.paths;
        totals.blocks+=path_.size();
        walk(layout,proofs,totals);
    }
    tails_=nullptr;
    lives_=nullptr;
}

// Cuts the path at everything that must keep its place.
void Branches::walk(const llvm::DataLayout& layout,Proofs& proofs,Paths& totals) {
    const llvm::BlockFrequencyInfo& frequencies=proofs.frequencies(*(*path_.front()).getParent());
    ops_.clear();
    stretches_.clear();
    operands_=0U;
    for (std::size_t k=0U;k<path_.size();++k) {
        BasicBlock& block=*path_[k];
        const Visits visited=visits_of(block,frequencies);
        BasicBlock::iterator at=block.begin();
        while (at!=block.end()) {
            // The window may move this instruction, so step past it first.
            Instruction& op=*at;
            ++at;
            if (k && llvm::isa<llvm::PHINode>(op)) continue;
            Op item=describe(op,layout);
            const bool last=k+1U==path_.size();
            if (op.isTerminator() && !last) {
                item.kind=Kind::branch;
                item.service=Service{};
            }
            const bool full=ops_.size()>=site_limit;
            const bool open=item.kind!=Kind::fixed && item.kind!=Kind::call;
            if (open && !(full && item.kind==Kind::branch)) {
                if (full) {
                    ++totals.ends.limit;
                    close(op,visited,proofs,totals);
                }
                operands_+=op.getNumOperands();
                ops_.push_back(item);
                if (item.kind!=Kind::branch) continue;
                const Index first=stretches_.empty()?0U:stretches_.back().last;
                stretches_.push_back(Stretch{&op,first,static_cast<Index>(ops_.size()),visited});
                continue;
            }
            if (!ops_.empty()) {
                if (op.isTerminator()) count_stop(block,full || !last,totals.ends);
                else count_end(op,totals.ends);
            }
            close(op,visited,proofs,totals);
        }
    }
}

// Everything collected so far is one window, and end stays behind it.
void Branches::close(Instruction& end,const Visits visited,Proofs& proofs,Paths& totals) {
    const Index n=static_cast<Index>(ops_.size());
    const Index first=stretches_.empty()?0U:stretches_.back().last;
    // Without later work there is nothing that could rise.
    const bool spans=!stretches_.empty() && n>stretches_.front().last && admissible(n,operands_);
    if (spans) {
        stretches_.push_back(Stretch{&end,first,n,visited});
        owner_.resize(n);
        home_.resize(n);
        planner_.begin(target(),n,static_cast<Index>(operands_)+n);
        // Each stretch but the last has at least its branch. Work may sink
        // into the last one even if it holds nothing yet.
        planner_.blocks(static_cast<Index>(stretches_.size()));
        for (Index block=0U;block<stretches_.size();++block) {
            for (Index k=stretches_[block].first;k<stretches_[block].last;++k) {
                owner_[k]=k;
                home_[k]=block;
                planner_.service(Site{k})=ops_[k].service;
                planner_.home(Site{k},block);
            }
        }
        llvm::Function& function=*end.getFunction();
        const BasicBlock& head=*(*ops_.front().instruction).getParent();
        (*lives_).scan(head);
        const Index at=static_cast<Index>(
            std::distance(head.begin(),(*ops_.front().instruction).getIterator()));
        binder_.bind(ops_,owner_,Setting{*lives_,at,at,true},proofs.aliases(function),totals.memory,planner_);
        control(proofs,totals);
        const stx_gate::Decision decision=planner_.settle();
        const bool won=decision.verdict==stx_gate::Verdict::improved;
        const stx_gate::Price& kept=won?decision.proposed:decision.before;
        const stx_priroda::Budget limits=stx_priroda::budget(target());
        totals.gate.note(decision);
        Index unused=0U;
        add(totals.evictions_before,scale(decision.before.evictions*256U,stretches_.front().visits),unused);
        add(totals.evictions_after,scale(kept.evictions*256U,stretches_.front().visits),unused);
        totals.sites+=n;
        totals.exits+=stretches_.size();
        totals.constrained+=static_cast<Cost>(kept.peak.integer>limits.integer_values ||
                                              kept.peak.vector>limits.vector_values);
        const std::span<const Exit> before=planner_.exits_before();
        const std::span<const Exit> after=planner_.exits_kept();
        weigh(totals.weighted.before,totals.work_before,before);
        weigh(totals.weighted.committed,totals.work_after,after);
        for (std::size_t k=0U;k<before.size();++k) {
            totals.exits_earlier+=static_cast<Cost>(after[k].finish.minimum<before[k].finish.minimum ||
                                                    after[k].finish.padded<before[k].finish.padded);
            totals.exits_shorter+=static_cast<Cost>(after[k].work<before[k].work);
        }
        if (won) commit(totals);
    }
    ops_.clear();
    stretches_.clear();
    operands_=0U;
}

// The first block of the window where LLVM allows this site to run.
Index Branches::rise(const Index site,Proofs& proofs,Paths& totals) const {
    const Index home=home_[site];
    const Op& item=ops_[site];
    // The ways out above do not need it, so it would only add to them.
    if (home && !stx_gate::study().raise) {
        ++totals.kept_below;
        return home;
    }
    // Arithmetic was only described as such if it is safe anywhere.
    if (item.kind==Kind::arithmetic || !home) return 0U;
    if (item.kind==Kind::store) {
        ++totals.held_stores;
        return home;
    }
    Index block=home;
    while (block) {
        // Ask at the first place in that block the window could put it.
        const Instruction& place=*ops_[stretches_[block-1U].first].instruction;
        if (!proofs.speculates(*item.instruction,place)) break;
        --block;
    }
    totals.held_loads+=static_cast<Cost>(block==home);
    return block;
}

// Whether a site has to stay above the branch that ends its block. Someone
// on the way out may want it, or a PHI below names it.
bool Branches::stays(const Index site) {
    const Instruction& op=*ops_[site].instruction;
    if (ops_[site].kind==Kind::store || binder_.escapes(op)) return true;
    for (const llvm::User* user : op.users()) {
        if (llvm::isa<llvm::PHINode>(user)) return true;
    }
    return false;
}

// The exit a path takes to this reader. Blocks behind the other side of a
// branch are reached through that branch, all others through the end.
Index Branches::exit_of(const BasicBlock& reader,const Index home,const llvm::DominatorTree& dominators) const {
    const Index last=static_cast<Index>(stretches_.size()-1U);
    for (Index exit=home;exit<last;++exit) {
        const BasicBlock& block=*(*stretches_[exit].end).getParent();
        const BasicBlock* onward=(*stretches_[exit+1U].end).getParent();
        for (const BasicBlock* to : llvm::successors(&block)) {
            if (to!=onward && dominators.dominates(to,&reader)) return exit;
        }
    }
    return last;
}

void Branches::deliver(const Index site,const llvm::DominatorTree& dominators) {
    // A result with very many readers is wanted everywhere. Its exits
    // still wait for it, only the work behind them is not added up.
    constexpr Index reader_limit=16U;
    const Instruction& op=*ops_[site].instruction;
    Index readers=0U;
    for (const llvm::User* user : op.users()) {
        const Instruction* reader=llvm::dyn_cast<Instruction>(user);
        if (!reader) continue;
        if (++readers>reader_limit) return;
        const Tails::const_iterator found=(*tails_).find(reader);
        if (found==(*tails_).end() || binder_.holds(*reader)) continue;
        const Index exit=exit_of(*(*reader).getParent(),home_[site],dominators);
        planner_.want(Site{site},exit,ranked((*found).second.cost));
    }
}

void Branches::control(Proofs& proofs,Paths& totals) {
    bool legal=true;
    const llvm::DominatorTree& dominators=proofs.dominators(*(*ops_.front().instruction).getFunction());
    for (Index k=0U;k<ops_.size();++k) {
        const Index home=home_[k];
        const Index exit=stretches_[home].last-1U;
        if (ops_[k].kind==Kind::branch) {
            planner_.branch(Site{k});
            if (home) legal=legal && planner_.require(Site{stretches_[home-1U].last-1U},Site{k},true);
            continue;
        }
        // What the way out does not read may sink into the path below.
        if (home+1U<stretches_.size() && stays(k)) legal=legal && planner_.require(Site{k},Site{exit},false);
        deliver(k,dominators);
        const Index top=rise(k,proofs,totals);
        if (top) legal=legal && planner_.require(Site{stretches_[top-1U].last-1U},Site{k},true);
    }
    if (!legal) llvm::report_fatal_error("invalid path edge");
}

// Every execution leaves the window once. Those that leave after a block
// are the visits it has beyond the next block of the path.
void Branches::weigh(Dates& total,Cost& work,const std::span<const Exit> exits) const {
    constexpr Cost unit=256U;
    Index unused=0U;
    for (std::size_t k=0U;k<exits.size();++k) {
        const Cost here=stretches_[k].visits.parts;
        const Cost onward=k+1U<exits.size()?std::min(here,stretches_[k+1U].visits.parts):0U;
        const Visits leaving{here-onward};
        add(total.minimum,scale(exits[k].finish.minimum*unit,leaving),unused);
        add(total.padded,scale(exits[k].finish.padded*unit,leaving),unused);
        add(work,scale(exits[k].work*unit,leaving),unused);
    }
}

void Branches::commit(Paths& totals) {
    ++totals.changed;
    const Cost risen=totals.risen;
    const std::span<const Index> route=planner_.route();
    Index block=static_cast<Index>(stretches_.size()-1U);
    Instruction* next=stretches_[block].end;
    for (std::size_t j=route.size();j!=0U;--j) {
        const Index site=route[j-1U];
        Instruction& op=*ops_[site].instruction;
        if (ops_[site].kind==Kind::branch) {
            block=home_[site];
            next=&op;
            continue;
        }
        if (op.getNextNode()!=next) op.moveBefore((*next).getIterator());
        next=&op;
        if (home_[site]==block) continue;
        if (home_[site]<block) {
            // Now it runs less often, which breaks no promise it made.
            ++totals.sunk;
            for (Index k=home_[site];k<block;++k) {
                static_cast<void>((*lives_).descend(op,*(*stretches_[k].end).getParent(),
                                                    *(*stretches_[k+1U].end).getParent()));
            }
            continue;
        }
        // This now runs on paths that never asked for it. LLVM's rule for
        // that: a poison result is harmless while unused, so the flags may
        // stay. Anything whose violation is undefined at once has to go,
        // and so does a source line the program may not have reached.
        op.dropUBImplyingAttrsAndMetadata();
        op.updateLocationAfterHoist();
        ++totals.risen;
        // Metadata of this kind that the program brought itself was dropped
        // just now with the rest, so nothing of the program's is replaced.
        if (!stx_gate::study().sink_raised) {
            llvm::LLVMContext& context=op.getContext();
            llvm::MDString* name=llvm::MDString::get(context,stx_llvm::raised_mark);
            op.setMetadata(llvm::LLVMContext::MD_pcsections,llvm::MDNode::get(context,name));
            ++totals.marked;
        }
        totals.risen_loads+=static_cast<Cost>(ops_[site].kind==Kind::load);
        // A single-entry PHI of a block now below is no name to use here.
        for (llvm::Use& operand : op.operands()) {
            const llvm::Value* source=original(operand.get());
            if (source!=operand.get()) operand.set(const_cast<llvm::Value*>(source));
        }
    }
    // Only a study raises work, so this case need not be fast.
    if (risen!=totals.risen) (*lives_).build(*(*stretches_.front().end).getFunction());
}
} // namespace stx_boot
