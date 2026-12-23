#include "gate.hpp"
#include <algorithm>
#include <stdexcept>

namespace stx_gate {
namespace {
using stx_priroda::dispatch::Candidate;
using stx_priroda::dispatch::Priority;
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
    return result;
}

Verdict judge(const Movement& movement) noexcept {
    if (movement.lower_rose || movement.upper_rose || movement.live_rose) return Verdict::rejected;
    if (movement.lower_fell || movement.upper_fell || movement.live_fell) return Verdict::improved;
    return Verdict::equal;
}

void Record::note(const Decision& decision) noexcept {
    ++windows;
    const bool won=decision.verdict==Verdict::improved;
    const bool lost=decision.verdict==Verdict::rejected;
    improved+=static_cast<Tick>(won);
    rejected+=static_cast<Tick>(lost);
    equal+=static_cast<Tick>(!won && !lost);
    same_order+=static_cast<Tick>(decision.same_order);
    unbounded+=static_cast<Tick>(!decision.bounded);
    relieved+=static_cast<Tick>(won && !decision.movement.lower_fell && !decision.movement.upper_fell);
    rejected_lower+=static_cast<Tick>(decision.movement.lower_rose);
    rejected_upper+=static_cast<Tick>(decision.movement.upper_rose);
    rejected_live+=static_cast<Tick>(decision.movement.live_rose);
    accumulate(before,decision.before.finish);
    accumulate(proposed,decision.proposed.finish);
    accumulate(committed,won?decision.proposed.finish:decision.before.finish);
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
    drains_=false;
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
    drains_=true;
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
    if (!drains_) return;
    clock.release(site,barrier_);
    if (nodes_[site.index].drains) clock.release(site,clock.finish());
}

void Planner::issue(Ready& clock,const Site site) noexcept {
    arrive(clock,site);
    const Dates done=clock.issue(site);
    ledger_.issue(site,clock.launched());
    const Node& node=nodes_[site.index];
    if (node.drains) barrier_=done;
    for (Count j=node.head;j!=absent;j=edges_[j].next) {
        if (edges_[j].completion) clock.release(Site{edges_[j].target},done);
    }
}

void Planner::restart() {
    if (!started_) described_.start();
    started_=true;
    ledger_=described_;
    barrier_=Dates{};
}

Price Planner::incoming() {
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    for (Count k=0U;k<nodes_.size();++k) issue(clock,Site{k});
    return Price{clock.finish(),ledger_.peak()};
}

Price Planner::price(const std::span<const Count> order) {
    if (order.size()!=nodes_.size()) throw std::invalid_argument("incomplete order");
    restart();
    Ready clock(target_,rows_);
    follow(clock);
    for (const Count site : order) issue(clock,Site{site});
    return Price{clock.finish(),ledger_.peak()};
}

Priority Planner::offer(const Ready& clock,const Site site,const Count previous) const noexcept {
    const Count cluster=nodes_[site.index].cluster;
    const bool adjacent=cluster!=absent && cluster==previous;
    const Candidate choice{site,ledger_.opens_excess(site),adjacent};
    return clock.price(choice);
}

Price Planner::propose(Count& choices) {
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
    while (!ready_.empty()) {
        choices+=static_cast<Count>(ready_.size()>1U);
        std::size_t take=0U;
        arrive(clock,Site{ready_[0U]});
        Priority best=offer(clock,Site{ready_[0U]},previous);
        for (std::size_t p=1U;p<ready_.size();++p) {
            const Site other{ready_[p]};
            arrive(clock,other);
            const Priority attempt=offer(clock,other,previous);
            if (!attempt.before(best)) continue;
            best=attempt;
            take=p;
        }
        ready_[take]=ready_.back();
        ready_.pop_back();
        const Site winner=best.site;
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
    return Price{clock.finish(),ledger_.peak()};
}

Decision Planner::settle() {
    Decision result{};
    result.bounded=bounded_;
    result.before=incoming();
    result.proposed=propose(result.choices);
    for (Count k=0U;k<route_.size();++k) result.same_order=result.same_order && route_[k]==k;
    result.movement=compare(result.before,result.proposed,stx_priroda::budget(target_),bounded_);
    result.verdict=judge(result.movement);
    if (result.verdict==Verdict::improved) return result;
    for (Count k=0U;k<route_.size();++k) route_[k]=k;
    return result;
}
} // namespace stx_gate
