#include "gate.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_gate {
namespace {
using stx_priroda::dispatch::Candidate;
using stx_priroda::dispatch::Ready;

void accumulate(Dates& total,const Dates cost) noexcept {
    total.minimum+=cost.minimum;
    total.padded+=cost.padded;
}

[[nodiscard]] Count excess(const Count live,const Count limit) noexcept {
    const Count over=std::max(live,limit)-limit;
    return over;
}
} // namespace

Movement compare(const Price& before,const Price& after,const Budget& limits,
                 const bool bounded) noexcept {
    const Count old_integers=excess(before.peak.integer,limits.integer_values);
    const Count old_vectors=excess(before.peak.vector,limits.vector_values);
    const Count integers=excess(after.peak.integer,limits.integer_values);
    const Count vectors=excess(after.peak.vector,limits.vector_values);
    Movement result{};
    result.lower_rose=after.finish.minimum>before.finish.minimum;
    result.lower_fell=after.finish.minimum<before.finish.minimum;
    result.upper_rose=after.finish.padded>before.finish.padded;
    result.upper_fell=bounded && after.finish.padded<before.finish.padded;
    // No budget is known for a value outside both banks. Its earlier
    // peak is the only limit there is, and a fall proves nothing.
    result.live_rose=integers>old_integers || vectors>old_vectors ||
                     after.peak.unresolved>before.peak.unresolved;
    result.live_fell=integers<old_integers || vectors<old_vectors;
    result.restored=(old_integers || old_vectors) && !integers && !vectors;
    return result;
}

Verdict judge(const Movement& movement) noexcept {
    if (movement.live_rose) return Verdict::rejected;
    if (movement.restored) return Verdict::improved;
    if (movement.lower_rose || movement.upper_rose) return Verdict::rejected;
    if (movement.lower_fell || movement.upper_fell || movement.live_fell) return Verdict::improved;
    return Verdict::equal;
}

void merge(Movement& whole,const Movement& part) noexcept {
    whole.lower_rose=whole.lower_rose || part.lower_rose;
    whole.upper_rose=whole.upper_rose || part.upper_rose;
    whole.live_rose=whole.live_rose || part.live_rose;
    whole.lower_fell=whole.lower_fell || part.lower_fell;
    whole.upper_fell=whole.upper_fell || part.upper_fell;
    whole.live_fell=whole.live_fell || part.live_fell;
}

void Record::note(const Decision& decision) noexcept {
    ++windows;
    const Movement& moved=decision.movement;
    const bool won=decision.verdict==Verdict::improved;
    const bool lost=decision.verdict==Verdict::rejected;
    improved+=static_cast<Tick>(won);
    rejected+=static_cast<Tick>(lost);
    equal+=static_cast<Tick>(!won && !lost);
    same_order+=static_cast<Tick>(decision.same_order);
    unbounded+=static_cast<Tick>(!decision.bounded);
    relieved+=static_cast<Tick>(won && !moved.lower_fell && !moved.upper_fell);
    rejected_lower+=static_cast<Tick>(lost && moved.lower_rose);
    rejected_upper+=static_cast<Tick>(lost && moved.upper_rose);
    rejected_live+=static_cast<Tick>(lost && moved.live_rose);
    Dates old=decision.before.finish;
    Dates next=decision.proposed.finish;
    if (!decision.bounded) {
        old.padded=0U;
        next.padded=0U;
    }
    accumulate(before,old);
    accumulate(proposed,next);
    accumulate(committed,won?next:old);
    if (!won || (!moved.lower_rose && !moved.upper_rose)) return;
    ++restored;
    accumulate(restored_cost,Dates{std::max(next.minimum,old.minimum)-old.minimum,
                                   std::max(next.padded,old.padded)-old.padded});
}

void Record::note_single(const Dates cost) noexcept {
    ++singles;
    accumulate(single,cost);
}

void Planner::begin(const Architecture target,const Count sites) {
    if (!sites || sites>stx_priroda::maximum_sites) throw std::invalid_argument("window size");
    target_=target;
    rows_.assign(sites,ReadyRow{});
    nodes_.assign(sites,Node{});
    edges_.clear();
    holds_=false;
    homes_=1U;
    bounded_=true;
    started_=false;
}

bool Planner::require(const Site from,const Site to,const bool completion) {
    if (from.index>=to.index || to.index>=nodes_.size()) return false;
    if (edges_.size()>=absent) throw std::length_error("window edges");
    const Count id=static_cast<Count>(edges_.size());
    Node& producer=nodes_[from.index];
    edges_.push_back(Edge{to.index,producer.head,completion});
    producer.head=id;
    ++nodes_[to.index].dependencies;
    return true;
}

void Planner::drain(const Site site) noexcept {
    nodes_[site.index].drains=true;
    holds_=true;
}

void Planner::branch(const Site site) noexcept {
    nodes_[site.index].branches=true;
    holds_=true;
}

void Planner::unbounded(const Site site) noexcept {
    nodes_[site.index].endless=true;
    bounded_=false;
}

// The stated long delay: each register can cover one known service while an
// unbounded delay lasts, so this is about the longest one an order could
// still hide. A longer one adds its excess to every order alike.
void Planner::stand_in() {
    if (bounded_) return;
    Tick longest=1U;
    for (std::size_t k=0U;k<rows_.size();++k) {
        const Service& known=rows_[k].service;
        if (!nodes_[k].endless) longest=std::max(longest,Tick{known.minimum}+known.padding);
    }
    const Budget limits=stx_priroda::budget(target_);
    const Tick most=std::numeric_limits<Count>::max();
    const Count delay=static_cast<Count>(
        std::min(most,longest*(limits.integer_values+limits.vector_values)));
    for (std::size_t k=0U;k<rows_.size();++k) {
        Service& known=rows_[k].service;
        if (nodes_[k].endless) known.padding=std::max(known.padding,delay);
    }
}

void Planner::home(const Site site,const Count block) {
    if (block>=nodes_.size()) throw std::invalid_argument("window block");
    nodes_[site.index].home=block;
    homes_=std::max(homes_,block+1U);
}

void Planner::follow(Ready& clock) const noexcept {
    for (std::size_t k=nodes_.size();k!=0U;--k) {
        const Site site{static_cast<Count>(k-1U)};
        for (Count j=nodes_[site.index].head;j!=absent;j=edges_[j].next) {
            if (edges_[j].completion) clock.follow(site,Site{edges_[j].target});
        }
    }
}

// The dates only ever move later, so an early call for a candidate that is
// not chosen yet is harmless.
void Planner::arrive(Ready& clock,const Site site) const noexcept {
    if (!holds_) return;
    clock.release(site,barrier_);
    if (nodes_[site.index].drains) clock.release(site,clock.finish());
}

void Planner::issue(Ready& clock,const Site site) noexcept {
    arrive(clock,site);
    const Dates done=clock.issue(site);
    ledger_.issue(site,clock.launched());
    const Node& node=nodes_[site.index];
    if (node.drains || node.branches) {
        barrier_.minimum=std::max(barrier_.minimum,done.minimum);
        barrier_.padded=std::max(barrier_.padded,done.padded);
    }
    Dates& exit=exits_[node.home];
    exit.minimum=std::max(exit.minimum,done.minimum);
    exit.padded=std::max(exit.padded,done.padded);
    for (Count j=node.head;j!=absent;j=edges_[j].next) {
        if (edges_[j].completion) clock.release(Site{edges_[j].target},done);
    }
}

void Planner::restart() {
    if (!started_) {
        described_.start();
        stand_in();
    }
    started_=true;
    ledger_=described_;
    barrier_=Dates{};
    exits_.assign(homes_,Dates{});
}

// Closes the order just issued. An exit also waits for all earlier blocks.
Price Planner::total() {
    for (std::size_t k=1U;k<exits_.size();++k) {
        exits_[k].minimum=std::max(exits_[k].minimum,exits_[k-1U].minimum);
        exits_[k].padded=std::max(exits_[k].padded,exits_[k-1U].padded);
    }
    return Price{exits_.back(),ledger_.peak()};
}

Price Planner::incoming() {
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    for (Count k=0U;k<nodes_.size();++k) issue(clock,Site{k});
    return total();
}

Price Planner::price(const std::span<const Count> order) {
    if (order.size()!=nodes_.size()) throw std::invalid_argument("incomplete order");
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    for (const Count site : order) issue(clock,Site{site});
    return total();
}

Planner::Offer Planner::offer(const Ready& clock,const Site site,const Count previous) const noexcept {
    const Node& node=nodes_[site.index];
    const bool adjacent=node.cluster!=absent && node.cluster==previous;
    const Candidate choice{site,ledger_.opens_excess(site),adjacent};
    return Offer{clock.price(choice),node.home};
}

bool Planner::preferred(const Offer& a,const Offer& b,const bool own_block_first) noexcept {
    if (own_block_first) {
        if (a.priority.launch!=b.priority.launch) return a.priority.launch<b.priority.launch;
        if (a.home!=b.home) return a.home<b.home;
    }
    return a.priority.before(b.priority);
}

// The preferred place in the ready list. One place may be left out, and is
// returned only if there is no other.
std::size_t Planner::choose(const Ready& clock,const bool own_block_first,const Count previous,
                            const std::size_t except) const noexcept {
    std::size_t take=except;
    Offer best{};
    for (std::size_t p=0U;p<ready_.size();++p) {
        if (p==except) continue;
        const Offer attempt=offer(clock,Site{ready_[p]},previous);
        if (take!=except && !preferred(attempt,best,own_block_first)) continue;
        best=attempt;
        take=p;
    }
    return take;
}

// Later starts wait for a branch. Work that fits beside it in the same tick
// goes first and does not delay it.
std::size_t Planner::fill(const Ready& clock,const bool own_block_first,const Count previous,
                          const std::size_t chosen,Tock& tock) const noexcept {
    const Tick launch=offer(clock,Site{ready_[chosen]},previous).priority.launch;
    if (launch!=tock.at) tock=Tock{launch,0U};
    ++tock.used;
    const Count width=stx_priroda::budget(target_).issue;
    if (!nodes_[ready_[chosen]].branches || tock.used>=width) return chosen;
    const std::size_t other=choose(clock,own_block_first,previous,chosen);
    const bool beside=offer(clock,Site{ready_[other]},previous).priority.launch==launch;
    return beside?other:chosen;
}

void Planner::ask(const bool own_block_first,Count& choices) {
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    ready_.clear();
    route_.clear();
    for (Count k=0U;k<nodes_.size();++k) {
        Node& node=nodes_[k];
        node.waiting=node.dependencies;
        if (!node.waiting) ready_.push_back(k);
    }
    Count previous=absent;
    Tock tock{};
    while (!ready_.empty()) {
        choices+=static_cast<Count>(ready_.size()>1U);
        if (holds_) {
            for (const Count site : ready_) arrive(clock,Site{site});
        }
        std::size_t take=choose(clock,own_block_first,previous,ready_.size());
        if (homes_>1U) take=fill(clock,own_block_first,previous,take,tock);
        const Site winner{ready_[take]};
        ready_[take]=ready_.back();
        ready_.pop_back();
        route_.push_back(winner.index);
        issue(clock,winner);
        const Node& node=nodes_[winner.index];
        previous=node.cluster;
        for (Count j=node.head;j!=absent;j=edges_[j].next) {
            Node& child=nodes_[edges_[j].target];
            --child.waiting;
            if (!child.waiting) ready_.push_back(edges_[j].target);
        }
    }
    // Every edge points forward, so the graph has no cycle.
    if (route_.size()!=nodes_.size()) throw std::logic_error("incomplete proposal");
}

// Compares the order priced last with another. No exit may pay for one
// that improved.
Movement Planner::against(const Price& before,const std::span<const Dates> exits,const Price& after) const {
    const Budget limits=stx_priroda::budget(target_);
    Movement whole=compare(before,after,limits,bounded_);
    for (std::size_t k=0U;k+1U<exits.size();++k) {
        merge(whole,compare(Price{exits[k],before.peak},Price{exits_[k],after.peak},limits,bounded_));
    }
    whole.restored=whole.restored && exits.size()==1U;
    return whole;
}

Decision Planner::settle() {
    Decision result{};
    result.bounded=bounded_;
    result.before=incoming();
    before_=exits_;
    Price best=result.before;
    best_exits_=before_;
    // Each attempt must beat the best so far, so a later one never trades
    // one cost for another. The order is priced afresh, whoever made it.
    bool tried=false;
    for (const bool own_block_first : {true,false}) {
        if (own_block_first && homes_==1U) continue;
        ask(own_block_first,result.choices);
        const Price offered=price(route_);
        const Movement movement=against(best,best_exits_,offered);
        if (judge(movement)==Verdict::improved) {
            best=offered;
            best_=route_;
            best_exits_=exits_;
            result.verdict=Verdict::improved;
        }
        if (tried) continue;
        tried=true;
        result.proposed=offered;
        result.movement=movement;
        for (Count k=0U;k<route_.size();++k) result.same_order=result.same_order && route_[k]==k;
    }
    if (result.verdict==Verdict::improved) {
        result.proposed=best;
        result.same_order=false;
        exits_=best_exits_;
        result.movement=against(result.before,before_,best);
        route_=best_;
        return result;
    }
    result.verdict=judge(result.movement);
    for (Count k=0U;k<route_.size();++k) route_[k]=k;
    return result;
}
} // namespace stx_gate
